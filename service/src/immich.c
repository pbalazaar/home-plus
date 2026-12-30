/* Home+ native service: the wallpaper from an Immich album. See immich.h. */
#include "immich.h"

#include "http_client.h"
#include "js.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <time.h>

#define MINUTE_MS     (60 * 1000LL)
#define DAY_MS        (24 * 60 * MINUTE_MS)
#define LOOK_MS       MINUTE_MS        /* with an album: how often it looks whether a change is due */
#define START_MS      (30 * 1000LL)    /* ...and first, once the service has started */
#define CLOCK_SET_MS  1798156800000LL  /* 2026-12-25: a clock from before isn't set yet (it is once the TV is on the network) */

#define QUIET_MS      10000            /* a server that says nothing for so long isn't there */
#define ALONE_MS      60000            /* all of one change: by itself, */
#define PHONE_MS      40000            /* ...for a phone that waits for it, */
#define NEXT_MS       15000            /* ...and for the launcher, which waits 20 s for an answer */

#define LIST_BYTES    (4 * 1024 * 1024)
#define MONTH_BYTES   (8 * 1024 * 1024) /* (some 250 bytes a photo) */
#define MAX_PHOTOS    1000000          /* the album's first million: more than anybody's, and a wrong count ends there */
#define MAX_MONTHS    100              /* asked for in one change */
#define MAX_PICTURES  8                /* ...and pictures, each of which turned out not to fit */
#define ID_LEN        40               /* a photo's id is a UUID */
#define NAME_UNITS    120

struct Immich {
    int refs; /* the owner's, and one for each job */
    int gone;
    ImmichOpts opts;
    struct Job *job;      /* the change on its way, whose answer counts; NULL: none */
    LoopTimerId timer;
    int failed;           /* changes in a row that brought nothing */
    int64_t not_before;   /* monotonic: the next try after one of those */
    int unseen;           /* the picture came while another app was in front, and Home+ hasn't been since */
    int64_t seen_at;      /* when it was first seen, if that was later: its time starts then */
};

typedef struct Waiting {
    ImmichDoneFn done;
    void *ctx;
    struct Waiting *next;
} Waiting;

/* One change: what's asked with, what came of it, who waits for it. The worker has it to itself until it's done. */
typedef struct Job {
    Immich *im;
    WorkId id;
    ImmichLink link;
    int phone;            /* a link that's tried: nothing is kept yet */
    int page_open;        /* the phone's page was open as it began: about to close, with its picture in */
    int64_t until;        /* monotonic: all of it, by then */
    int64_t at;           /* the place in the album the last picture had; -1: anywhere */
    char asset[ID_LEN];   /* that picture: passed over while there's another */
    ImmichWantedFn wanted;
    void *wanted_ctx;
    Waiting *waiting;

    LangProblem *err;
    char where[64];       /* what went wrong, for the log: no address in it */
    char album[ID_LEN];
    char *name;
    int same;             /* the one on show came round again: with no data either, there's no other that fits */
    WallpaperFit unfit;   /* what was wrong with others, if it says something about the album */
    uint8_t *data;
    size_t len;
} Job;

/* ------------------------------------------------------------------ the link */

/* The segment after /<name>/ in a path, and where that begins; NULL if it isn't there */
static const char *after(const char *path, const char *name, size_t *before)
{
    size_t n = strlen(name);
    for (const char *p = path; (p = strchr(p, '/')); p++) {
        if (strncmp(p + 1, name, n) || p[1 + n] != '/' || !p[2 + n] || p[2 + n] == '/') continue;
        *before = (size_t)(p - path);
        return p + 2 + n;
    }
    return NULL;
}

int immich_link(const char *text, ImmichLink *out)
{
    memset(out, 0, sizeof *out);
    /* (a phone's Share sheet may put words around it) */
    const char *at = text;
    while (at && *at && strncasecmp(at, "http://", 7) && strncasecmp(at, "https://", 8)) at++;
    if (!at || !*at) return 0;
    size_t len = 0;
    while (at[len] && !js_space(at + len)) len++;
    char *url = strndup(at, len);
    ParsedUrl u;
    int ok = url && url_parse(url, &u) == 0;
    free(url);
    if (!ok) return 0;

    size_t before = 0;
    const char *id = after(u.path, "share", &before);
    if (!id) {
        id = after(u.path, "s", &before);
        out->slug = 1;
    }
    if (!id) return 0;
    char *part = strndup(id, strcspn(id, "/")), *said = part ? url_decode(part, 0) : NULL;
    char host[URL_HOST_MAX];
    url_host_port(&u, host);
    int n = snprintf(out->server, sizeof out->server, "%s://%s%s%s%.*s", u.scheme, u.userinfo, u.userinfo[0] ? "@" : "", host,
                     (int)before, u.path);
    ok = said && said[0] && strlen(said) < sizeof out->id && n > 0 && (size_t)n < sizeof out->server;
    if (ok) memcpy(out->id, said, strlen(said) + 1);
    free(part);
    free(said);
    return ok;
}

/* ------------------------------------------------------------------ which picture, and when */

/* About 0.62 of the way round, by a step that shares no factor with n, so each place comes once before one comes again.
 * Neighbours in the list were taken together: the next picture is from another day. */
int64_t immich_step(int64_t n)
{
    if (n < 3) return 1;
    for (int64_t step = (n * 618 + 500) / 1000;; step++) {
        int64_t a = step, b = n;
        while (b) {
            int64_t r = a % b;
            a = b;
            b = r;
        }
        if (a == 1) return step; /* (n - 1 is the last that can be) */
    }
}

int immich_minutes(const cJSON *prefs)
{
    int64_t m = js_int(prefs, "wallpaperMinutes");
    return m == 15 || m == 60 ? (int)m : IMMICH_DAY;
}

int64_t immich_wait(int failed)
{
    return failed <= 0 ? 1 : failed == 1 ? 10 : 60;
}

static int same_day(int64_t a, int64_t b)
{
    time_t ta = (time_t)(a / 1000), tb = (time_t)(b / 1000);
    struct tm x, y;
    tzset(); /* (the TV's time zone may have been set since) */
    return localtime_r(&ta, &x) && localtime_r(&tb, &y) && x.tm_year == y.tm_year && x.tm_yday == y.tm_yday;
}

int immich_due(int64_t now, int64_t last, int minutes)
{
    if (now < CLOCK_SET_MS) return 0;
    if (last > now) return last - now > DAY_MS; /* the clock was wrong when it came */
    return minutes < IMMICH_DAY ? now - last >= minutes * MINUTE_MS : !same_day(now, last);
}

static int64_t waits_by(const Immich *im)
{
    return im->opts.monotonic ? im->opts.monotonic() : monotonic_ms();
}

static int busy(const Immich *im)
{
    return im->opts.busy && im->opts.busy(im->opts.ctx);
}

/* ------------------------------------------------------------------ config.json */

static cJSON *read_config(Immich *im)
{
    return im->opts.read_config ? im->opts.read_config(im->opts.ctx) : config_read();
}

static int write_config(Immich *im, const cJSON *cfg)
{
    return im->opts.write_config ? im->opts.write_config(cfg, im->opts.ctx) : config_write(cfg);
}

/* What config.json has of an album, as a link; 0 if it has none */
static int album_of(const cJSON *cfg, ImmichLink *link)
{
    const cJSON *a = js_get(cfg, "immich");
    const char *server = js_str(a, "server"), *key = js_str(a, "key"), *slug = js_str(a, "slug");
    const char *id = key[0] ? key : slug;
    memset(link, 0, sizeof *link);
    if (!server[0] || !id[0] || strlen(server) >= sizeof link->server || strlen(id) >= sizeof link->id) return 0;
    memcpy(link->server, server, strlen(server) + 1);
    memcpy(link->id, id, strlen(id) + 1);
    link->slug = !key[0];
    return 1;
}

char *immich_album(Immich *im)
{
    ImmichLink link;
    cJSON *cfg = im ? read_config(im) : NULL;
    char *name = album_of(cfg, &link) ? strdup(js_str(js_get(cfg, "immich"), "name")) : NULL;
    cJSON_Delete(cfg);
    return name;
}

/* ------------------------------------------------------------------ on a worker: asking the server */

static int fail(Job *j, const char *where, int status, LangProblem *err) /* takes err; the first one counts */
{
    if (j->err) {
        problem_free(err);
        return -1;
    }
    j->err = err;
    snprintf(j->where, sizeof j->where, "%s: %d", where, status);
    return -1;
}

static int unreachable(Job *j, const char *where, int status)
{
    return fail(j, where, status, problem("Home+ couldn’t reach that server"));
}

/* What a link that let Home+ in is told when it no longer does */
static int refused(Job *j, const char *where, int status)
{
    return fail(j, where, status, problem("That share link has expired, or was deleted"));
}

/* GET <server>/api<path>, with the link as Immich's own page sends it. 0 once the server has answered, whatever it said
 * (resp is the caller's to free); 1 if that's more than most bytes; -1 if there's no answer, and the change is over. */
static int ask(Job *j, WorkTask *task, const char *where, const char *path, size_t most, HttpClientResp *resp)
{
    memset(resp, 0, sizeof *resp);
    int64_t left = j->until - monotonic_ms();
    if (left <= 0 || work_is_cancelled(task)) return unreachable(j, where, HTTP_ERR_TIMEOUT);
    char *id = url_encode(j->link.id);
    StrBuf url;
    sb_init(&url);
    sb_printf(&url, "%s/api%s%c%s=%s", j->link.server, path, strchr(path, '?') ? '&' : '?', j->link.slug ? "slug" : "key", id ? id : "");
    free(id);
    HttpClientReq req = { .url = url.data, .timeout_ms = left < QUIET_MS ? (int)left : QUIET_MS, .deadline_ms = (int)left, .max_body_bytes = most };
    int rc = http_fetch(&req, task, resp);
    sb_free(&url);
    if (rc == 0) return 0;
    HttpClientErr why = resp->err;
    int certificate = !strncmp(resp->error, "TLS certificate error", 21);
    http_client_resp_free(resp);
    if (why == HTTP_ERR_TOO_LARGE) return 1;
    if (certificate) return fail(j, where, why, problem("This TV doesn’t trust that server’s certificate"));
    return unreachable(j, where, why);
}

/* The same for JSON, and *status is what the server said (0: more than most bytes). What it holds with a 200, or NULL:
 * said then has the server's own message. */
static cJSON *ask_json(Job *j, WorkTask *task, const char *where, const char *path, size_t most, int *status, char said[80])
{
    HttpClientResp resp;
    *status = 0;
    said[0] = '\0';
    if (ask(j, task, where, path, most, &resp) != 0) return NULL;
    *status = resp.status;
    cJSON *o = js_parse(resp.body, resp.body_len);
    http_client_resp_free(&resp);
    if (*status == 200) return o;
    snprintf(said, 80, "%s", js_str(o, "message"));
    cJSON_Delete(o);
    return NULL;
}

static int safe_id(const char *id) /* one that goes into an address as it is */
{
    size_t n = 0;
    while (is_word_or_dash(id[n])) n++;
    return n > 0 && n < ID_LEN && !id[n];
}

/* A server that's there and says no: the link is out, the server is down behind its proxy, or it isn't what it was */
static int said_no(Job *j, const char *where, int status)
{
    if (status == 401 || status == 403) return refused(j, where, status);
    if (status >= 500) return unreachable(j, where, status);
    return fail(j, where, status, problem("Home+ can’t read albums from that version of Immich"));
}

/* Which album the link is for. Asked each time: a link that's been given a password since says so only here. */
static int find_album(Job *j, WorkTask *task)
{
    int status;
    char said[80];
    cJSON *o = ask_json(j, task, "link", "/shared-links/me", LIST_BYTES, &status, said);
    if (j->err) return -1;
    const cJSON *album = js_get(o, "album");
    const char *id = js_str(album, "id");
    int rc = 0;
    if (safe_id(id)) {
        snprintf(j->album, sizeof j->album, "%s", id);
        j->name = js_first(js_str(album, "albumName"), NAME_UNITS);
    } else if (!strcmp(js_str(o, "type"), "INDIVIDUAL")) {
        rc = fail(j, "link", status, problem("That link shares single photos. Home+ needs one for an album."));
    } else if (status == 401 && contains_ci(said, "password")) {
        rc = fail(j, "link", status, problem("That share link has a password. Home+ needs one without."));
    } else if (status == 401 && said[0]) {
        rc = refused(j, "link", status);
    } else if (status >= 500) {
        rc = unreachable(j, "link", status);
    } else {
        rc = fail(j, "link", status, problem("That server doesn’t answer as Immich does"));
    }
    cJSON_Delete(o);
    return rc;
}

/* A month of the album, from its first place there to the next one's: its photos' ids in the server's order, "" for
 * what's no landscape photo (a video, a portrait) */
typedef struct {
    char *when;
    int64_t first;
    int asked;
    char (*ids)[ID_LEN];
    int64_t n;
} Month;

static int get_month(Job *j, WorkTask *task, Month *m)
{
    StrBuf path;
    char *when = url_encode(m->when), said[80];
    int status;
    sb_init(&path);
    sb_printf(&path, "/timeline/bucket?albumId=%s&timeBucket=%s", j->album, when ? when : "");
    cJSON *o = ask_json(j, task, "month", path.data, MONTH_BYTES, &status, said);
    sb_free(&path);
    free(when);
    m->asked = 1;
    if (j->err) return -1;
    if (!status) return 0; /* (tens of thousands in one month: on without them) */
    const cJSON *id = js_get(o, "id"), *image = js_get(o, "isImage"), *ratio = js_get(o, "ratio");
    if (!cJSON_IsArray(id) || !cJSON_IsArray(image) || !cJSON_IsArray(ratio)) {
        cJSON_Delete(o);
        return said_no(j, "month", status);
    }
    m->ids = calloc((size_t)cJSON_GetArraySize(id) + 1, sizeof *m->ids);
    const cJSON *i = id->child, *is = image->child, *r = ratio->child;
    for (; m->ids && i && is && r; i = i->next, is = is->next, r = r->next, m->n++) {
        if (cJSON_IsTrue(is) && cJSON_IsNumber(r) && r->valuedouble > 1 && cJSON_IsString(i) && safe_id(i->valuestring))
            memcpy(m->ids[m->n], i->valuestring, strlen(i->valuestring) + 1);
    }
    cJSON_Delete(o);
    return 0;
}

/* A photo as Immich makes it for its own viewer, and as it was edited there. 0: j->data is it, or it doesn't fit
 * (j->unfit) or isn't there any more; -1: no use in going on. */
static int get_picture(Job *j, WorkTask *task, const char *id)
{
    char path[128];
    HttpClientResp resp;
    snprintf(path, sizeof path, "/assets/%s/thumbnail?size=preview&edited=true", id);
    int rc = ask(j, task, "picture", path, WALLPAPER_ALBUM_BYTES, &resp);
    if (rc != 0) return rc < 0 ? -1 : 0;
    int status = resp.status;
    if (status == 200) {
        WallpaperFit fit = wallpaper_album_fit(resp.body, resp.body_len);
        if (fit == WALLPAPER_FITS) {
            j->data = (uint8_t *)resp.body;
            j->len = resp.body_len;
            resp.body = NULL;
        } else if (fit == WALLPAPER_NOT_JPEG || (fit == WALLPAPER_TOO_SMALL && j->unfit != WALLPAPER_NOT_JPEG)) {
            j->unfit = fit;
        }
    }
    http_client_resp_free(&resp);
    /* (a photo deleted since is a 400, one whose preview isn't made yet a 404) */
    return status == 401 || status == 403 || status >= 500 ? said_no(j, "picture", status) : 0;
}

static int no_landscape(Job *j)
{
    return fail(j, "album", 0, problem("Home+ found no landscape photo in that album"));
}

/* The month place at is in: the last of n whose first place isn't after it */
static Month *month_of(Month *months, int n, int64_t at)
{
    int lo = 0, hi = n - 1;
    while (lo < hi) {
        int mid = lo + (hi - lo + 1) / 2;
        if (months[mid].first <= at) lo = mid;
        else hi = mid - 1;
    }
    return &months[lo];
}

static LangProblem *why_unfit(WallpaperFit unfit) /* NULL: it says nothing */
{
    if (unfit == WALLPAPER_NOT_JPEG) return problem("That server’s previews aren’t JPEG, and this TV opens no others");
    if (unfit == WALLPAPER_TOO_SMALL) return problem("The photos in that album are too small for a TV");
    return NULL;
}

/* Round the album from where it was, to the first photo that fits */
static int find_picture(Job *j, WorkTask *task, Month *months, int nmonths, int64_t total)
{
    int64_t step = immich_step(total), at = j->at;
    if (at < 0) {
        uint32_t any = 0;
        random_bytes((unsigned char *)&any, sizeof any);
        at = any;
    }
    at %= total;
    int asked = 0, tried = 0;
    int64_t left = total;
    for (; left && tried < MAX_PICTURES; left--) {
        at = (at + step) % total;
        Month *m = month_of(months, nmonths, at);
        if (!m->asked) {
            if (asked == MAX_MONTHS) continue;
            asked++;
            if (get_month(j, task, m) != 0) return -1;
        }
        int64_t in = at - m->first;
        if (in >= m->n || !m->ids[in][0]) continue;
        if (!strcmp(m->ids[in], j->asset)) {
            j->same = 1;
            continue;
        }
        tried++;
        j->at = at;
        if (get_picture(j, task, m->ids[in]) != 0) return -1;
        if (!j->data) continue;
        memcpy(j->asset, m->ids[in], ID_LEN);
        return 0;
    }
    if (!left && j->same) return 0;
    if (!tried) return no_landscape(j);
    LangProblem *why = why_unfit(j->unfit);
    return fail(j, "picture", tried, why ? why : problem("Home+ couldn’t get a photo from that album"));
}

static void fetch(WorkTask *task, void *ctx)
{
    Job *j = ctx;
    if (find_album(j, task) != 0) return;
    char path[128], said[80];
    int status, n = 0;
    snprintf(path, sizeof path, "/timeline/buckets?albumId=%s", j->album);
    cJSON *list = ask_json(j, task, "album", path, LIST_BYTES, &status, said);
    if (j->err) return;
    if (!cJSON_IsArray(list)) {
        cJSON_Delete(list);
        said_no(j, "album", status);
        return;
    }
    int64_t total = 0;
    Month *months = calloc((size_t)cJSON_GetArraySize(list) + 1, sizeof *months);
    const cJSON *item;
    cJSON_ArrayForEach(item, list) {
        int64_t count = js_int(item, "count");
        if (!months || count <= 0 || total == MAX_PHOTOS) continue;
        months[n++] = (Month){ .when = strdup(js_str(item, "timeBucket")), .first = total };
        total = count < MAX_PHOTOS - total ? total + count : MAX_PHOTOS;
    }
    cJSON_Delete(list);
    if (total) find_picture(j, task, months, n, total);
    else no_landscape(j);
    for (int i = 0; i < n; i++) {
        free(months[i].when);
        free(months[i].ids);
    }
    free(months);
}

/* ------------------------------------------------------------------ on the loop: what comes of it */

static void unref(Immich *im)
{
    if (--im->refs == 0) free(im);
}

static void on_timer(Loop *loop, void *ctx);

static void look_in(Immich *im, int64_t ms)
{
    if (im->timer) loop_timer_cancel(im->opts.loop, im->timer);
    im->timer = loop_timer_add(im->opts.loop, ms, 0, on_timer, im);
}

/* It's written down with the album as it is now, before the picture takes its place: one can't be there without the
 * other. If the picture can't be kept, the album is as it was. */
static LangProblem *keep(Immich *im, Job *j)
{
    cJSON *cfg = read_config(im), *was = cJSON_Duplicate(js_get(cfg, "immich"), 1), *a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "server", j->link.server);
    cJSON_AddStringToObject(a, j->link.slug ? "slug" : "key", j->link.id);
    cJSON_AddStringToObject(a, "album", j->album);
    cJSON_AddStringToObject(a, "name", j->name ? j->name : "");
    cJSON_AddNumberToObject(a, "at", (double)j->at);
    cJSON_AddStringToObject(a, "asset", j->asset);
    cJSON_AddNumberToObject(a, "changed", (double)clock_now_ms());
    js_set(cfg, "immich", a);
    LangProblem *err = write_config(im, cfg) == 0 ? NULL : problem_raw(CONFIG_NOT_WRITTEN);
    if (!err && j->data && (err = wallpaper_save_album(im->opts.wallpaper, j->data, j->len))) {
        if (was) js_set(cfg, "immich", was);
        else cJSON_DeleteItemFromObjectCaseSensitive(cfg, "immich");
        was = NULL;
        write_config(im, cfg);
    }
    cJSON_Delete(was);
    cJSON_Delete(cfg);
    return err;
}

/* None of those it tried fits: the next try goes on from there, or it would meet the same ones for good */
static void move_on(Immich *im, int64_t at)
{
    cJSON *cfg = read_config(im), *a = cJSON_GetObjectItemCaseSensitive(cfg, "immich");
    if (cJSON_IsObject(a) && js_int(a, "at") != at) {
        js_set(a, "at", cJSON_CreateNumber((double)at));
        write_config(im, cfg);
    }
    cJSON_Delete(cfg);
}

static void answer(Job *j, LangProblem *err) /* takes err: each one who waits has a copy */
{
    while (j->waiting) {
        Waiting *w = j->waiting;
        j->waiting = w->next;
        w->done(err ? problem_raw(problem_message(err)) : NULL, w->ctx);
        free(w);
    }
    problem_free(err);
}

static void job_free(Job *j)
{
    problem_free(j->err);
    free(j->name);
    free(j->data);
    unref(j->im);
    free(j);
}

static void on_fetched(Loop *loop, void *ctx, int cancelled)
{
    (void)loop;
    Job *j = ctx;
    Immich *im = j->im;
    int counts = !cancelled && !im->gone && im->job == j;
    if (im->job == j) im->job = NULL;
    /* Another link, a picture from the phone or Remove Wallpaper came first; or whoever wanted it has gone; or the
     * phone's page has been opened since, which the launcher would take this for the picture of, and close */
    if (counts && (j->phone ? j->wanted && !j->wanted(j->wanted_ctx) : !j->page_open && busy(im))) counts = 0;
    if (!counts) {
        answer(j, problem_raw("cancelled"));
        job_free(j);
        return;
    }
    int64_t at = j->at;
    LangProblem *err = j->err;
    j->err = NULL;
    if (!err) err = keep(im, j);
    if (!err) {
        im->failed = 0;
        im->not_before = 0;
        im->seen_at = 0;
        im->unseen = !j->phone && !j->waiting && im->opts.in_front && !im->opts.in_front(im->opts.ctx);
        if (!j->data && j->waiting && !(err = why_unfit(j->unfit))) err = problem("There’s no other landscape photo in that album");
        look_in(im, LOOK_MS);
    } else {
        log_msg("immich: no new picture: %s%s%s", problem_message(err), j->where[0] ? ", " : "", j->where);
        if (!j->phone) move_on(im, at);
        if (!j->phone && !j->waiting) im->not_before = waits_by(im) + immich_wait(im->failed++) * MINUTE_MS;
    }
    answer(j, err);
    job_free(j);
}

static void drop(Immich *im)
{
    if (!im->job) return;
    work_cancel(im->opts.work, im->job->id);
    im->job = NULL; /* (its answer still comes, and is dropped) */
}

static void wait_for(Job *j, ImmichDoneFn done, void *ctx)
{
    if (!done) return;
    Waiting *w = malloc(sizeof *w);
    *w = (Waiting){ done, ctx, j->waiting };
    j->waiting = w;
}

static Job *job_new(Immich *im, const ImmichLink *link, int64_t ms)
{
    Job *j = calloc(1, sizeof *j);
    im->refs++;
    j->im = im;
    j->link = *link;
    j->page_open = busy(im);
    j->until = monotonic_ms() + ms;
    j->at = -1;
    return j;
}

static void start(Immich *im, Job *j)
{
    im->job = j;
    j->id = work_submit(im->opts.work, fetch, on_fetched, j);
    if (j->id) return;
    fail(j, "start", 0, problem_raw("not enough memory"));
    on_fetched(im->opts.loop, j, 0);
}

/* The next picture of the album there is; 0 if there's none */
static int change(Immich *im, const cJSON *cfg, int64_t ms, ImmichDoneFn done, void *ctx)
{
    ImmichLink link;
    if (!album_of(cfg, &link)) return 0;
    const cJSON *a = js_get(cfg, "immich");
    Job *j = job_new(im, &link, ms);
    j->at = js_int(a, "at");
    if (j->at < 0) j->at = 0;
    /* (with the picture itself gone, the one it was will do again) */
    if (wallpaper_is_set(im->opts.wallpaper)) snprintf(j->asset, sizeof j->asset, "%s", js_str(a, "asset"));
    wait_for(j, done, ctx);
    start(im, j);
    return 1;
}

/* ------------------------------------------------------------------ for the others */

Immich *immich_new(const ImmichOpts *opts)
{
    if (!opts || !opts->loop || !opts->work || !opts->wallpaper) return NULL;
    Immich *im = calloc(1, sizeof *im);
    if (!im) return NULL;
    im->refs = 1;
    im->opts = *opts;
    return im;
}

void immich_free(Immich *im)
{
    if (!im) return;
    drop(im);
    im->gone = 1;
    if (im->timer) loop_timer_cancel(im->opts.loop, im->timer);
    im->timer = 0;
    unref(im);
}

void immich_seen(Immich *im)
{
    if (!im || !im->unseen) return;
    im->unseen = 0;
    im->seen_at = clock_now_ms();
}

int immich_look(Immich *im)
{
    ImmichLink link;
    cJSON *cfg = read_config(im);
    int album = album_of(cfg, &link);
    int64_t last = js_int(js_get(cfg, "immich"), "changed");
    if (im->unseen && im->opts.in_front && im->opts.in_front(im->opts.ctx)) immich_seen(im); /* (back from standby with nothing new in front) */
    if (im->seen_at > last) last = im->seen_at;
    int held = im->job || im->unseen || waits_by(im) < im->not_before || busy(im);
    if (album && !held && (!wallpaper_is_set(im->opts.wallpaper) || immich_due(clock_now_ms(), last, immich_minutes(js_get(cfg, "prefs")))))
        change(im, cfg, ALONE_MS, NULL, NULL);
    int more = album || config_unread(cfg); /* (it may be there the next time) */
    cJSON_Delete(cfg);
    return more;
}

static void on_timer(Loop *loop, void *ctx)
{
    (void)loop;
    Immich *im = ctx;
    im->timer = 0;
    if (immich_look(im)) look_in(im, LOOK_MS); /* (with no album it stops: the next one starts it again) */
}

void immich_start(Immich *im)
{
    if (im) look_in(im, env_i64("HOMEPLUS_IMMICH_START_MS", START_MS));
}

void immich_use(Immich *im, const char *text, ImmichWantedFn wanted, void *wanted_ctx, ImmichDoneFn done, void *ctx)
{
    ImmichLink link;
    if (!immich_link(text, &link)) {
        done(problem("That isn’t the share link of an Immich album"), ctx);
        return;
    }
    drop(im);
    Job *j = job_new(im, &link, PHONE_MS);
    j->phone = 1;
    j->wanted = wanted;
    j->wanted_ctx = wanted_ctx;
    wait_for(j, done, ctx);
    start(im, j);
}

void immich_next(Immich *im, ImmichDoneFn done, void *ctx)
{
    if (im->job && !im->job->phone && im->job->waiting) {
        wait_for(im->job, done, ctx);
        return;
    }
    drop(im); /* (a link tried for a phone's page that's no longer on the TV; or a change by itself, which may take longer
               * than the launcher waits) */
    cJSON *cfg = read_config(im);
    if (!change(im, cfg, NEXT_MS, done, ctx)) done(problem_raw("no album"), ctx);
    cJSON_Delete(cfg);
}

static void anew(Immich *im)
{
    drop(im);
    im->unseen = im->failed = 0;
    im->not_before = im->seen_at = 0;
}

void immich_person(Immich *im)
{
    anew(im);
    look_in(im, LOOK_MS); /* (it stops by itself where there's no album) */
}

int immich_forget(Immich *im)
{
    if (!im) return 0;
    anew(im);
    cJSON *cfg = read_config(im);
    int rc = config_unread(cfg) ? -1 : 0;
    if (js_get(cfg, "immich")) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "immich");
        rc = write_config(im, cfg);
    }
    cJSON_Delete(cfg);
    return rc;
}

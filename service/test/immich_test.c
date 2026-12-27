/* Home+ native service: unit tests for immich.{c,h}: a share link, the way round an album, when a change is due, and all
 * of it against a stand-in for an Immich server that answers as 2.7.5 and 4.0.1 did. */
#include "immich.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <time.h>
#include <unistd.h>

#include "http_server.h"
#include "util.h"

static int checks, fails;

#define CHECK(cond, ...)                                      \
    do {                                                      \
        checks++;                                             \
        if (!(cond)) {                                        \
            fails++;                                          \
            fprintf(stderr, "FAIL [%s:%d]: ", __FILE__, __LINE__); \
            fprintf(stderr, __VA_ARGS__);                     \
            fprintf(stderr, "\n");                            \
        }                                                     \
    } while (0)

#define MINUTE (60 * 1000LL)
#define DAY    (24 * 60 * MINUTE)
#define NOON   1798891200000LL /* 2027-01-02 12:00 UTC */
#define KEY    "aVeryLong-Share_Key0123456789"
#define NAME   "Summer by the lake"

/* ------------------------------------------------------------------ a stand-in Immich */

typedef struct {
    const char *id, *month;
    int video;
    double ratio;
    int w, h;         /* its preview's; 0: 1920x1440 */
    int status;       /* what's said when it's asked for; 0: 200 */
    const char *type; /* what its preview is: NULL for a JPEG, else something else */
    size_t bytes;     /* of picture data; 0: a few */
} Photo;

static struct {
    Photo photo[64];
    int n;
    const char *name;
    int status;          /* a server that says only this; 0: Immich */
    const char *broken;  /* requests whose address has this get "status_of_broken" */
    int status_of_broken;
    const char *hold;    /* ...and those with this wait for let_go() */
    HttpReq *held[8];
    int nheld;
    int asked, pictures; /* requests, and those for a picture */
    int odd;             /* requests Immich's own page wouldn't make */
    char last_picture[64];
} imm;

static Loop *loop;
static int port;

static uint8_t *jpeg(int w, int h, size_t fill, unsigned char with, size_t *len)
{
    uint8_t head[] = { 0xff, 0xd8, 0xff, 0xe0, 0, 16, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0,
                       0xff, 0xc0, 0, 17, 8, (uint8_t)(h >> 8), (uint8_t)h, (uint8_t)(w >> 8), (uint8_t)w, 3, 1, 0x22, 0, 2, 0x11, 1, 3, 0x11, 1,
                       0xff, 0xda, 0, 12, 3, 1, 0, 2, 0x11, 3, 0x11, 0, 0x3f, 0 };
    uint8_t *b = malloc(sizeof head + fill + 2);
    memcpy(b, head, sizeof head);
    memset(b + sizeof head, with, fill);
    b[sizeof head + fill] = 0xff;
    b[sizeof head + fill + 1] = 0xd9;
    *len = sizeof head + fill + 2;
    return b;
}

static void said(HttpReq *req, int status, const char *message)
{
    char json[256];
    snprintf(json, sizeof json, "{\"message\":\"%s\",\"error\":\"Unauthorized\",\"statusCode\":%d}", message, status);
    http_reply_json_str(req, status, json);
}

static void months(HttpReq *req)
{
    cJSON *list = cJSON_CreateArray();
    for (int i = 0; i < imm.n;) {
        int from = i;
        while (i < imm.n && !strcmp(imm.photo[i].month, imm.photo[from].month)) i++;
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "timeBucket", imm.photo[from].month);
        cJSON_AddNumberToObject(m, "count", i - from);
        cJSON_AddItemToArray(list, m);
    }
    http_reply_json(req, 200, list);
    cJSON_Delete(list);
}

static void month(HttpReq *req, const char *which)
{
    cJSON *o = cJSON_CreateObject(), *id = cJSON_AddArrayToObject(o, "id"), *image = cJSON_AddArrayToObject(o, "isImage"),
          *ratio = cJSON_AddArrayToObject(o, "ratio");
    for (int i = 0; i < imm.n; i++) {
        if (strcmp(imm.photo[i].month, which)) continue;
        cJSON_AddItemToArray(id, cJSON_CreateString(imm.photo[i].id));
        cJSON_AddItemToArray(image, cJSON_CreateBool(!imm.photo[i].video));
        cJSON_AddItemToArray(ratio, cJSON_CreateNumber(imm.photo[i].ratio));
    }
    http_reply_json(req, 200, o);
    cJSON_Delete(o);
}

static void picture(HttpReq *req, const char *id)
{
    imm.pictures++;
    snprintf(imm.last_picture, sizeof imm.last_picture, "%s", id);
    for (int i = 0; i < imm.n; i++) {
        const Photo *p = &imm.photo[i];
        if (strcmp(p->id, id)) continue;
        if (p->status) {
            said(req, p->status, "Asset media not found");
            return;
        }
        if (p->type) {
            http_reply(req, 200, p->type, NULL, "RIFF....WEBPVP8 ", 16);
            return;
        }
        size_t len;
        uint8_t *b = jpeg(p->w ? p->w : 1920, p->h ? p->h : 1440, p->bytes ? p->bytes : 64, (unsigned char)(i + 1), &len);
        http_reply(req, 200, "image/jpeg", NULL, b, len);
        free(b);
        return;
    }
    said(req, 400, "Not found or no asset.view access");
}

static void answer(HttpReq *req)
{
    const char *path = http_req_path(req);
    char *key = http_req_query_param(req, "key"), *slug = http_req_query_param(req, "slug");
    char *album = http_req_query_param(req, "albumId"), *when = http_req_query_param(req, "timeBucket");
    char *size = http_req_query_param(req, "size"), *edited = http_req_query_param(req, "edited");
    int good = (key && !slug && !strcmp(key, KEY)) || (slug && !key && !strcmp(slug, "our walls"));
    int ours = album && !strcmp(album, "11111111-2222-3333-4444-555555555555");
    if (strcmp(http_req_method(req), "GET")) imm.odd++;
    if (imm.status) {
        said(req, imm.status, "no");
    } else if (imm.broken && strstr(http_req_raw_path(req), imm.broken)) {
        said(req, imm.status_of_broken, "no");
    } else if (!strncmp(path, "/shop/", 6)) {
        http_reply_text(req, 200, "text/html", "<html><body>A shop</body></html>");
    } else if (strncmp(path, "/api/", 5)) {
        said(req, 404, "Cannot GET");
    } else if (!strcmp(path, "/api/shared-links/me")) {
        if (good) {
            cJSON *o = cJSON_Parse("{\"id\":\"l1\",\"type\":\"ALBUM\",\"allowDownload\":false,"
                                   "\"album\":{\"id\":\"11111111-2222-3333-4444-555555555555\",\"assetCount\":3}}");
            cJSON_AddStringToObject(cJSON_GetObjectItem(o, "album"), "albumName", imm.name);
            http_reply_json(req, 200, o);
            cJSON_Delete(o);
        } else if (key && !strcmp(key, "single")) {
            http_reply_json_str(req, 200, "{\"id\":\"l2\",\"type\":\"INDIVIDUAL\",\"assets\":[{\"id\":\"a\"}]}");
        } else {
            said(req, 401, key && !strcmp(key, "locked") ? "Password required" : slug ? "Invalid share slug" : "Invalid share key");
        }
    } else if (!good) {
        said(req, 401, "Invalid share key");
        imm.odd++;
    } else if (!strcmp(path, "/api/timeline/buckets") && ours) {
        months(req);
    } else if (!strcmp(path, "/api/timeline/bucket") && ours && when) {
        month(req, when);
    } else if (!strncmp(path, "/api/assets/", 12) && strstr(path, "/thumbnail") && size && !strcmp(size, "preview") && edited) {
        char id[64];
        snprintf(id, sizeof id, "%.*s", (int)(strstr(path, "/thumbnail") - path - 12), path + 12);
        picture(req, id);
    } else {
        said(req, 404, "Cannot GET");
        imm.odd++;
    }
    free(key);
    free(slug);
    free(album);
    free(when);
    free(size);
    free(edited);
}

static void on_gone(HttpReq *req, void *ctx)
{
    for (int i = 0; i < imm.nheld; i++) {
        if (imm.held[i] == req) imm.held[i] = NULL;
    }
}

static void immich(HttpReq *req, void *ctx)
{
    imm.asked++;
    if (imm.hold && strstr(http_req_raw_path(req), imm.hold) && imm.nheld < 8) {
        imm.held[imm.nheld++] = req;
        http_req_hold(req, on_gone, NULL);
        return;
    }
    answer(req);
}

static void let_go(void)
{
    imm.hold = NULL;
    for (int i = 0; i < imm.nheld; i++) {
        if (imm.held[i]) answer(imm.held[i]);
    }
    imm.nheld = 0;
}

/* An album: landscape photos L1.. with a video, portraits and a square one among them, over three months */
static void album_of_ten(void)
{
    static const Photo ten[] = {
        { "L1", "2026-12-01", .ratio = 1.333 }, { "V1", "2026-12-01", .video = 1, .ratio = 1.778 },
        { "P1", "2026-12-01", .ratio = 0.75 },  { "L2", "2026-12-01", .ratio = 1.5, .w = 2160, .h = 1440 },
        { "S1", "2026-07-01", .ratio = 1 },     { "L3", "2026-07-01", .ratio = 1.778, .w = 2560, .h = 1440 },
        { "L4", "2026-07-01", .ratio = 1.333 }, { "P2", "2024-03-01", .ratio = 0.563 },
        { "L5", "2024-03-01", .ratio = 1.333 }, { "L6", "2024-03-01", .ratio = 1.001 }
    };
    let_go();
    memset(&imm, 0, sizeof imm);
    memcpy(imm.photo, ten, sizeof ten);
    imm.n = 10;
    imm.name = NAME;
}

/* ------------------------------------------------------------------ what the module is given */

static cJSON *cfg;
static int cant_read, cant_write, busy_now, front_now, changes;
static int64_t clock_is, waits_are;

static int64_t the_clock(void) { return clock_is; }
static int64_t the_waits(void) { return waits_are; }
static int in_front(void *ctx) { return front_now; }
static int busy(void *ctx) { return busy_now; }
static void changed(void *ctx) { changes++; }

static cJSON *rd(void *ctx)
{
    if (!cant_read) return cJSON_Duplicate(cfg, 1);
    cJSON *none = cJSON_CreateObject(); /* (as config_read()'s) */
    none->valueint = EIO;
    return none;
}

static int wr(const cJSON *c, void *ctx)
{
    if (cant_write || c->valueint) return -1;
    cJSON_Delete(cfg);
    cfg = cJSON_Duplicate(c, 1);
    return 0;
}

static const cJSON *saved(const char *key)
{
    return cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(cfg, "immich"), key);
}

static const char *saved_str(const char *key)
{
    const char *s = cJSON_GetStringValue(saved(key));
    return s ? s : "";
}

static double saved_num(const char *key)
{
    const cJSON *v = saved(key);
    return cJSON_IsNumber(v) ? v->valuedouble : -1;
}

typedef struct {
    int times;
    char why[256];
} Said;

static void on_done(LangProblem *err, void *ctx)
{
    Said *s = ctx;
    s->times++;
    snprintf(s->why, sizeof s->why, "%s", err ? problem_message(err) : "");
    problem_free(err);
}

static void turn(int ms) /* the loop, for so long */
{
    for (int64_t until = monotonic_ms() + ms; monotonic_ms() < until;) loop_step(loop, 5);
}

static int waited(const int *count, int want) /* until there are so many; 0 after 10 s */
{
    for (int64_t until = monotonic_ms() + 10000; *count < want && monotonic_ms() < until;) loop_step(loop, 20);
    return *count >= want;
}

static char log_file[] = "/tmp/homeplus-immich-log-XXXXXX";

static int given_up(void) /* changes that brought nothing, by the log: their answer has been dealt with then */
{
    char *text = read_file_all(log_file, 1 << 20, NULL);
    int n = 0;
    for (const char *at = text; at && (at = strstr(at, "immich: no new picture")); at++) n++;
    free(text);
    return n;
}

static const char *link_to(const char *rest)
{
    static char url[4][256];
    static int i;
    i = (i + 1) % 4;
    snprintf(url[i], sizeof url[i], "http://127.0.0.1:%d%s", port, rest);
    return url[i];
}

static const char *use(Immich *im, const char *text)
{
    static Said s;
    s = (Said){ 0 };
    immich_use(im, text, NULL, NULL, on_done, &s);
    if (!waited(&s.times, 1)) return "(no answer)";
    return s.why;
}

static const char *next(Immich *im)
{
    static Said s;
    s = (Said){ 0 };
    immich_next(im, on_done, &s);
    if (!waited(&s.times, 1)) return "(no answer)";
    return s.why;
}

/* ------------------------------------------------------------------ the pieces */

static void test_link(void)
{
    static const struct { const char *text, *server, *id; int slug; } good[] = {
        { "https://photos.example.com/share/" KEY, "https://photos.example.com", KEY, 0 },
        { "  http://192.168.1.20:2283/share/" KEY "\n", "http://192.168.1.20:2283", KEY, 0 },
        { "https://photos.example.com/share/" KEY "/photos/123?x=1#y", "https://photos.example.com", KEY, 0 },
        { "https://photos.example.com/share/" KEY "?password=1", "https://photos.example.com", KEY, 0 },
        { "https://photos.example.com/s/our%20walls", "https://photos.example.com", "our walls", 1 },
        { "https://photos.example.com/s/summer", "https://photos.example.com", "summer", 1 },
        { "https://example.com/immich/share/" KEY, "https://example.com/immich", KEY, 0 },
        { "https://example.com/s/share/" KEY, "https://example.com/s", KEY, 0 },
        { "Our album: https://photos.example.com/share/" KEY " - have a look", "https://photos.example.com", KEY, 0 },
        { "HTTPS://Photos.Example.com/share/" KEY, NULL, KEY, 0 },
        { "http://[fd00::20]:2283/share/" KEY, "http://[fd00::20]:2283", KEY, 0 },
        { "https://photos.example.com:443/share/" KEY, NULL, KEY, 0 },
    };
    static const char *const bad[] = {
        "", "   ", "photos", ("photos.example.com/share/" KEY), "https://photos.example.com/", "https://photos.example.com/share",
        "https://photos.example.com/share/", "https://photos.example.com/share//", "https://photos.example.com/albums/123",
        "https://photos.example.com/shares/abc", "ftp://photos.example.com/share/abc", "https:///share/abc", "http://", "https://",
        "https://photos.example.com/share/%00", "https://photos.example.com/?u=/share/abc",
    };
    ImmichLink l;
    for (size_t i = 0; i < sizeof good / sizeof good[0]; i++) {
        CHECK(immich_link(good[i].text, &l), "taken: %s", good[i].text);
        if (good[i].server) CHECK(!strcmp(l.server, good[i].server), "its server: %s", l.server);
        CHECK(!strcmp(l.id, good[i].id) && l.slug == good[i].slug, "its key: %s", l.id);
    }
    for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) CHECK(!immich_link(bad[i], &l), "turned down: \"%s\"", bad[i]);
    CHECK(!immich_link(NULL, &l), "nothing");
    char text[2048];
    memset(text, 'k', sizeof text);
    memcpy(text, "https://a.b/share/", 18);
    text[18 + 255] = '\0';
    CHECK(immich_link(text, &l) && strlen(l.id) == 255, "a long key");
    memset(text + 18, 'k', 300);
    text[18 + 256] = '\0';
    CHECK(!immich_link(text, &l), "one too long isn't cut short");
    memset(text, 'p', sizeof text);
    memcpy(text, "https://a.b/", 12);
    memcpy(text + 1100, "/share/k", 9);
    CHECK(!immich_link(text, &l), "nor a server's address");
}

static void test_step(void)
{
    int all = 1, once = 1;
    char *seen = malloc(5000);
    for (int64_t n = 1; n <= 5000; n += n < 1200 ? 1 : 137) {
        int64_t step = immich_step(n), at = 0;
        if (step < 1 || (n > 1 && step >= n)) all = 0;
        memset(seen, 0, 5000);
        for (int64_t i = 0; i < n; i++) {
            at = (at + step) % n;
            if (seen[at]++) once = 0;
        }
    }
    free(seen);
    CHECK(all, "a step is within the album");
    CHECK(once, "each place once before one comes again, whatever the length");
    CHECK(immich_step(100) == 63 && immich_step(1000) == 619, "about 0.62 of the way: %lld, %lld",
          (long long)immich_step(100), (long long)immich_step(1000));
    CHECK(immich_step(1000000) > 600000 && immich_step(1000000) < 640000, "a large album's too");
}

static void test_due(void)
{
    cJSON *prefs = cJSON_Parse("{\"wallpaperMinutes\":15}");
    CHECK(immich_minutes(prefs) == 15, "15 minutes");
    cJSON_SetNumberValue(cJSON_GetObjectItem(prefs, "wallpaperMinutes"), 60);
    CHECK(immich_minutes(prefs) == 60, "an hour");
    cJSON_SetNumberValue(cJSON_GetObjectItem(prefs, "wallpaperMinutes"), 1440);
    CHECK(immich_minutes(prefs) == IMMICH_DAY, "a day");
    cJSON_SetNumberValue(cJSON_GetObjectItem(prefs, "wallpaperMinutes"), 1);
    CHECK(immich_minutes(prefs) == IMMICH_DAY, "nothing else");
    cJSON_Delete(prefs);
    CHECK(immich_minutes(NULL) == IMMICH_DAY, "every day, unless asked otherwise");

    CHECK(!immich_due(NOON, NOON, 15) && !immich_due(NOON + 15 * MINUTE - 1, NOON, 15), "not before 15 minutes");
    CHECK(immich_due(NOON + 15 * MINUTE, NOON, 15), "after them");
    CHECK(!immich_due(NOON + 59 * MINUTE, NOON, 60) && immich_due(NOON + 60 * MINUTE, NOON, 60), "an hour");
    setenv("TZ", "UTC0", 1);
    CHECK(!immich_due(NOON + 12 * 60 * MINUTE - 1, NOON, IMMICH_DAY), "the same day until midnight");
    CHECK(immich_due(NOON + 12 * 60 * MINUTE, NOON, IMMICH_DAY), "and then another");
    setenv("TZ", "XYZ-9", 1); /* nine hours ahead: noon in UTC is 21:00 there */
    CHECK(!immich_due(NOON + 179 * MINUTE, NOON, IMMICH_DAY) && immich_due(NOON + 180 * MINUTE, NOON, IMMICH_DAY), "midnight where the TV is");
    setenv("TZ", "UTC0", 1);
    CHECK(immich_due(NOON + 366 * DAY, NOON, IMMICH_DAY), "the same day a year on is another day");
    CHECK(!immich_due(1000, 0, 15) && !immich_due(1767225600000LL, 0, IMMICH_DAY), "a clock that isn't set changes nothing");
    CHECK(immich_due(NOON, 0, 15) && immich_due(NOON, 0, IMMICH_DAY), "one that never came is due");
    CHECK(!immich_due(NOON, NOON + 5 * MINUTE, 15), "a clock put back a little");
    CHECK(immich_due(NOON, NOON + 400 * DAY, IMMICH_DAY), "one that was years ahead when the last came");
    CHECK(immich_wait(0) == 1 && immich_wait(1) == 10 && immich_wait(2) == 60 && immich_wait(50) == 60, "1, 10, then every 60 minutes");
}

/* ------------------------------------------------------------------ the whole */

typedef struct {
    char dir[64];
    WorkPool *work;
    Wallpaper *wall;
    Immich *im;
} World;

static World world(void)
{
    World w = { .dir = "/tmp/homeplus-immich-XXXXXX" };
    if (!mkdtemp(w.dir)) exit(1);
    cJSON_Delete(cfg);
    cfg = cJSON_Parse("{\"other\":1}");
    cant_read = cant_write = busy_now = changes = 0;
    front_now = 1;
    clock_is = NOON;
    waits_are = 1000;
    album_of_ten();
    w.work = work_pool_new(loop, 4);
    w.wall = wallpaper_new(&(WallpaperOpts){ .dir = w.dir, .changed = changed });
    w.im = immich_new(&(ImmichOpts){
        .loop = loop, .work = w.work, .wallpaper = w.wall, .in_front = in_front, .busy = busy,
        .read_config = rd, .write_config = wr, .monotonic = the_waits,
    });
    return w;
}

static void leave(World *w)
{
    CHECK(imm.odd == 0, "nothing was asked that Immich's own page wouldn't ask: %d", imm.odd);
    immich_free(w->im);
    let_go();
    turn(20);
    work_pool_free(w->work);
    wallpaper_free(w->wall);
    char file[128];
    snprintf(file, sizeof file, "%s/wallpaper.jpg", w->dir);
    unlink(file);
    rmdir(w->dir);
}

static void test_use(void)
{
    World w = world();
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), ""), "an album's link");
    CHECK(!strcmp(saved_str("server"), link_to("")) && !strcmp(saved_str("key"), KEY) && !saved("slug"), "it's kept");
    CHECK(!strcmp(saved_str("name"), NAME) && !strcmp(saved_str("album"), "11111111-2222-3333-4444-555555555555"), "with the album's name");
    CHECK(saved_str("asset")[0] == 'L' && saved_num("changed") == (double)NOON, "and which picture, since when");
    CHECK(cJSON_GetObjectItem(cfg, "other") != NULL, "beside what was there");
    CHECK(wallpaper_is_set(w.wall) && changes == 1, "the picture is there, and the launcher told once");
    char *name = immich_album(w.im);
    CHECK(name && !strcmp(name, NAME), "the album's name");
    free(name);

    char first[64];
    snprintf(first, sizeof first, "%s", saved_str("asset"));
    static const struct { const char *rest, *why; } no[] = {
        { "/albums/123", "That isn’t the share link of an Immich album" },
        { "/share/locked", "That share link has a password. Home+ needs one without." },
        { "/share/gone", "That share link has expired, or was deleted" },
        { "/s/nobody", "That share link has expired, or was deleted" },
        { "/share/single", "That link shares single photos. Home+ needs one for an album." },
        { "/shop/share/" KEY, "That server doesn’t answer as Immich does" },
        { "/nowhere/share/" KEY, "That server doesn’t answer as Immich does" },
    };
    for (size_t i = 0; i < sizeof no / sizeof no[0]; i++) {
        const char *why = use(w.im, link_to(no[i].rest));
        CHECK(!strcmp(why, no[i].why), "%s: %s", no[i].rest, why);
    }
    CHECK(!strcmp(use(w.im, "http://127.0.0.1:9/share/abc"), "Home+ couldn’t reach that server"), "nobody there");
    imm.status = 502;
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "Home+ couldn’t reach that server"), "a proxy whose server is down");
    imm.status = 0;
    CHECK(!strcmp(saved_str("asset"), first) && !strcmp(saved_str("key"), KEY) && changes == 1, "the album there was stays through all of it");

    CHECK(!strcmp(use(w.im, link_to("/s/our%20walls")), ""), "a link with a name");
    CHECK(!strcmp(saved_str("slug"), "our walls") && !saved("key"), "in place of the other");
    CHECK(!strcmp(next(w.im), ""), "and it works again from config.json");
    leave(&w);
}

static void test_round(void)
{
    World w = world();
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), ""), "the album");
    int counts[7] = { 0 }, others = 0, twice = 0;
    char before[64] = "";
    for (int i = 0; i < 18; i++) {
        const char *id = saved_str("asset");
        if (id[0] == 'L' && id[1] >= '1' && id[1] <= '6') counts[id[1] - '0']++;
        else others++;
        if (!strcmp(id, before)) twice++;
        snprintf(before, sizeof before, "%s", id);
        if (i % 6 == 5) {
            int round = i / 6 + 1, even = 1;
            for (int k = 1; k <= 6; k++) even &= counts[k] == round;
            CHECK(even, "after %d pictures each of the six landscape photos came %d times: %d %d %d %d %d %d", i + 1, round, counts[1],
                  counts[2], counts[3], counts[4], counts[5], counts[6]);
        }
        const char *why = next(w.im);
        CHECK(!strcmp(why, ""), "the next: %s", why);
    }
    CHECK(!others, "no video, portrait or square one");
    CHECK(!twice, "never the same twice running");
    CHECK(changes == 19, "each is a new wallpaper: %d", changes);

    /* The album changes: one photo less, more of them, another name */
    imm.photo[imm.n++] = (Photo){ "L7", "2024-03-01", .ratio = 1.5 };
    imm.name = "Winter";
    memmove(&imm.photo[0], &imm.photo[1], sizeof imm.photo[0] * (size_t)--imm.n);
    int l7 = 0, l1 = 0;
    for (int i = 0; i < 12; i++) {
        CHECK(!strcmp(next(w.im), ""), "still the next");
        l7 += !strcmp(saved_str("asset"), "L7");
        l1 += !strcmp(saved_str("asset"), "L1");
    }
    CHECK(l7 >= 1 && l1 == 0, "one added comes up, one taken out doesn't: %d, %d", l7, l1);
    CHECK(!strcmp(saved_str("name"), "Winter"), "the album's new name");
    leave(&w);
}

/* Two TVs with the same album, or one with its link sent again, don't start with the same picture */
static void test_start_anywhere(void)
{
    World w = world();
    static char ids[60][8];
    for (int i = 0; i < 60; i++) {
        snprintf(ids[i], sizeof ids[i], "B%d", i);
        imm.photo[i] = (Photo){ ids[i], "2026-02-01", .ratio = 1.5 };
    }
    imm.n = 60;
    char first[64] = "";
    int others = 0;
    for (int i = 0; i < 8; i++) {
        CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), ""), "the album");
        if (!i) snprintf(first, sizeof first, "%s", saved_str("asset"));
        others += strcmp(saved_str("asset"), first) != 0;
    }
    CHECK(others > 0, "eight times the same first picture of sixty");
    leave(&w);
}

static void test_unfit(void)
{
    World w = world();
    /* All but one can't be shown, each in a way of its own */
    imm.photo[0].type = "image/webp";                       /* L1 */
    imm.photo[3].w = 6480, imm.photo[3].h = 1440;           /* L2: over 8.3 megapixels */
    imm.photo[5].w = 500, imm.photo[5].h = 300;             /* L3 */
    imm.photo[6].status = 404;                              /* L4: no preview yet */
    imm.photo[8].bytes = WALLPAPER_ALBUM_BYTES;             /* L5 */
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "") && !strcmp(saved_str("asset"), "L6"), "passed over, to the one that fits");
    CHECK(!strcmp(next(w.im), "That server’s previews aren’t JPEG, and this TV opens no others"), "and no other, with the reason that tells most");
    imm.photo[0].status = 404;
    CHECK(!strcmp(next(w.im), "The photos in that album are too small for a TV"), "or the next one");
    CHECK(changes == 1 && !strcmp(saved_str("asset"), "L6"), "it stays");
    leave(&w);

    w = world();
    for (int i = 0; i < imm.n; i++) imm.photo[i].type = i % 2 ? "image/webp" : "image/jxl";
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "That server’s previews aren’t JPEG, and this TV opens no others"), "previews in another format");
    album_of_ten();
    for (int i = 0; i < imm.n; i++) imm.photo[i].w = 320, imm.photo[i].h = 240;
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "The photos in that album are too small for a TV"), "small photos");
    album_of_ten();
    for (int i = 0; i < imm.n; i++) imm.photo[i].status = 404;
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "Home+ couldn’t get a photo from that album"), "none made yet");
    album_of_ten();
    for (int i = 0; i < imm.n; i++) imm.photo[i].ratio = 0.75;
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "Home+ found no landscape photo in that album") && imm.pictures == 0, "portraits only");
    imm.n = 0;
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "Home+ found no landscape photo in that album"), "an empty album");
    album_of_ten();
    for (int i = 0; i < imm.n; i++) imm.photo[i].status = i % 2 ? 404 : 400;
    use(w.im, link_to("/share/" KEY));
    CHECK(imm.pictures == 6, "each is tried once: %d", imm.pictures);
    CHECK(!wallpaper_is_set(w.wall) && !cJSON_GetObjectItem(cfg, "immich") && changes == 0, "nothing was kept");
    leave(&w);
}

static void test_one_photo(void)
{
    World w = world();
    imm.n = 3; /* L1, a video, a portrait */
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), "") && !strcmp(saved_str("asset"), "L1"), "an album with one");
    CHECK(!strcmp(next(w.im), "There’s no other landscape photo in that album"), "the next: said so");
    CHECK(changes == 1 && imm.pictures == 1, "and not sent again");
    clock_is += DAY;
    immich_look(w.im);
    for (int64_t until = monotonic_ms() + 10000; saved_num("changed") != (double)clock_is && monotonic_ms() < until;) turn(5);
    CHECK(saved_num("changed") == (double)clock_is && changes == 1, "by itself: it's looked at once a day");
    int asked = imm.asked;
    clock_is += MINUTE;
    immich_look(w.im);
    turn(100);
    CHECK(imm.asked == asked, "not every minute");
    leave(&w);
}

static void test_by_itself(void)
{
    World w = world();
    CHECK(immich_look(w.im) == 0, "no album: nothing to look after");
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), ""), "the album");
    int asked = imm.asked;
    CHECK(immich_look(w.im) == 1, "an album");
    turn(100);
    CHECK(imm.asked == asked, "not due yet");
    clock_is += DAY;
    immich_look(w.im);
    CHECK(waited(&changes, 2), "another day, another picture");
    CHECK(saved_num("changed") == (double)clock_is, "from now on");

    cJSON_AddItemToObject(cfg, "prefs", cJSON_Parse("{\"wallpaperMinutes\":15}"));
    clock_is += 14 * MINUTE;
    immich_look(w.im);
    turn(100);
    CHECK(changes == 2, "14 minutes");
    clock_is += MINUTE;
    immich_look(w.im);
    CHECK(waited(&changes, 3), "15 minutes");

    /* The phone's page is open: a change would be taken for the picture it sends */
    busy_now = 1;
    clock_is += 15 * MINUTE;
    asked = imm.asked;
    immich_look(w.im);
    turn(100);
    CHECK(imm.asked == asked, "not while the phone's page is open");
    busy_now = 0;
    imm.hold = "/thumbnail";
    immich_look(w.im);
    CHECK(waited(&imm.nheld, 1), "a change on its way");
    busy_now = 1;
    let_go();
    turn(150);
    CHECK(changes == 3, "nor one that was on its way as the page opened");
    int kept_at = (int)saved_num("at");
    imm.hold = NULL;
    CHECK(!strcmp(next(w.im), "") && changes == 4, "asked for while the page is still open, it comes: the page has its picture, and closes");
    CHECK((int)saved_num("at") != kept_at, "the next one");
    clock_is += 15 * MINUTE;
    busy_now = 0;
    immich_look(w.im);
    CHECK(waited(&changes, 5), "but once it's closed");

    /* Behind another app: one, and the next once Home+ has been in front */
    front_now = 0;
    clock_is += 15 * MINUTE;
    immich_look(w.im);
    CHECK(waited(&changes, 6), "one while Home+ isn't in front");
    clock_is += 60 * MINUTE;
    immich_look(w.im);
    turn(100);
    CHECK(changes == 6, "and no other: nobody has seen that one");
    front_now = 1;
    immich_seen(w.im);
    immich_look(w.im);
    turn(100);
    CHECK(changes == 6, "seen now, its 15 minutes begin");
    clock_is += 15 * MINUTE;
    immich_look(w.im);
    CHECK(waited(&changes, 7), "and end");
    front_now = 0;
    clock_is += 15 * MINUTE;
    immich_look(w.im);
    CHECK(waited(&changes, 8), "again behind an app");
    front_now = 1; /* (without a word: the TV came back from standby to Home+) */
    immich_look(w.im);
    clock_is += 15 * MINUTE;
    immich_look(w.im);
    CHECK(waited(&changes, 9), "it's seen all the same");

    /* The picture's file is gone: another at once, whatever the clock says */
    char file[128];
    snprintf(file, sizeof file, "%s/wallpaper.jpg", w.dir);
    unlink(file);
    wallpaper_free(w.wall); /* (as after a restart: it looks again) */
    immich_free(w.im);
    w.wall = wallpaper_new(&(WallpaperOpts){ .dir = w.dir, .changed = changed });
    w.im = immich_new(&(ImmichOpts){ .loop = loop, .work = w.work, .wallpaper = w.wall, .in_front = in_front, .busy = busy, .read_config = rd, .write_config = wr, .monotonic = the_waits });
    clock_is = 5000;
    immich_look(w.im);
    CHECK(waited(&changes, 10) && wallpaper_is_set(w.wall), "a picture that's gone is brought back");
    leave(&w);
}

static void test_failing(void)
{
    World w = world();
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), ""), "the album");
    char first[64];
    snprintf(first, sizeof first, "%s", saved_str("asset"));
    imm.status = 503;
    clock_is += DAY;
    static const int minutes[] = { 1, 10, 60, 60 };
    for (int i = 0; i < 4; i++) {
        int asked = imm.asked, before = given_up();
        immich_look(w.im);
        for (int64_t until = monotonic_ms() + 10000; given_up() == before && monotonic_ms() < until;) turn(5);
        CHECK(imm.asked == asked + 1 && given_up() == before + 1, "try %d", i + 1);
        asked = imm.asked;
        waits_are += minutes[i] * MINUTE - 1;
        immich_look(w.im);
        turn(60);
        CHECK(imm.asked == asked, "not again before %d minutes", minutes[i]);
        waits_are += 1;
    }
    CHECK(changes == 1 && !strcmp(saved_str("asset"), first) && wallpaper_is_set(w.wall), "the picture stays");
    CHECK(!strcmp(next(w.im), "Home+ couldn’t reach that server"), "Next Picture says so");
    imm.status = 0;
    immich_look(w.im);
    CHECK(waited(&changes, 2), "the server is back: so is the next picture (Next Picture's own failure is no reason to wait)");

    /* The link stops working, then works again */
    imm.broken = "shared-links/me";
    imm.status_of_broken = 401;
    CHECK(!strcmp(next(w.im), "That share link has expired, or was deleted"), "a link that's out");
    imm.broken = "timeline/buckets";
    imm.status_of_broken = 404;
    CHECK(!strcmp(next(w.im), "Home+ can’t read albums from that version of Immich"), "an Immich without that call");
    imm.broken = "timeline/bucket?";
    CHECK(!strcmp(next(w.im), "Home+ can’t read albums from that version of Immich"), "or the other");
    imm.broken = NULL;
    CHECK(changes == 2 && !strcmp(next(w.im), "") && changes == 3, "and on");

    /* The next eight can't be shown: the try after goes on from there */
    let_go();
    memset(&imm, 0, sizeof imm);
    imm.name = NAME;
    static char ids[30][8];
    for (int i = 0; i < 30; i++) {
        snprintf(ids[i], sizeof ids[i], "A%d", i);
        imm.photo[i] = (Photo){ ids[i], i < 15 ? "2026-02-01" : "2026-01-01", .ratio = 1.5, .status = i == 11 ? 0 : 404 };
    }
    imm.n = 30;
    cJSON_SetNumberValue(cJSON_GetObjectItem(cJSON_GetObjectItem(cfg, "immich"), "at"), 21); /* A11 is the 20th from there, in steps of 19 */
    int tries = 0;
    while (tries < 5 && strcmp(next(w.im), "")) tries++;
    CHECK(tries == 2 && !strcmp(saved_str("asset"), "A11"), "the one that can be shown is found: %d tries before it", tries);
    leave(&w);
}

static int wanted_now;
static int wanted(void *ctx) { return wanted_now; }

static void test_late(void)
{
    World w = world();
    Said a = { 0 }, b = { 0 }, c = { 0 };

    /* Two links: the later one counts */
    imm.hold = "/thumbnail";
    immich_use(w.im, link_to("/share/" KEY), NULL, NULL, on_done, &a);
    CHECK(waited(&imm.nheld, 1), "the first link's picture is on its way");
    immich_use(w.im, link_to("/s/our%20walls"), NULL, NULL, on_done, &b);
    CHECK(waited(&imm.nheld, 2), "and the second's");
    let_go();
    CHECK(waited(&a.times, 1) && waited(&b.times, 1), "both are answered");
    CHECK(a.why[0] && !b.why[0] && changes == 1 && !strcmp(saved_str("slug"), "our walls"), "the later one counts: \"%s\", \"%s\"", a.why, b.why);

    /* The page closed meanwhile */
    a = (Said){ 0 };
    imm.hold = "/thumbnail";
    wanted_now = 1;
    immich_use(w.im, link_to("/share/" KEY), wanted, NULL, on_done, &a);
    CHECK(waited(&imm.nheld, 1), "a link's picture is on its way");
    wanted_now = 0;
    let_go();
    CHECK(waited(&a.times, 1) && a.why[0] && changes == 1 && saved("slug"), "and nobody wants it any more");

    /* Next Picture twice is one change, and both hear of it */
    a = b = (Said){ 0 };
    int pictures = imm.pictures;
    imm.hold = "/thumbnail";
    immich_next(w.im, on_done, &a);
    CHECK(waited(&imm.nheld, 1), "the next is on its way");
    immich_next(w.im, on_done, &b);
    let_go();
    CHECK(waited(&a.times, 1) && waited(&b.times, 1) && !a.why[0] && !b.why[0], "both are told");
    CHECK(changes == 2 && imm.pictures == pictures + 1, "one picture");

    /* One that began by itself may take longer than the launcher waits: Next Picture begins its own */
    a = (Said){ 0 };
    clock_is += DAY;
    imm.hold = "/thumbnail";
    immich_look(w.im);
    CHECK(waited(&imm.nheld, 1), "a change by itself is on its way");
    immich_next(w.im, on_done, &a);
    CHECK(waited(&imm.nheld, 2), "Next Picture asks anew, with its own time");
    let_go();
    CHECK(waited(&a.times, 1) && !a.why[0], "it's told of its own");
    turn(50);
    CHECK(changes == 3, "and the other brings nothing");

    /* Forgotten meanwhile (Remove Wallpaper, a phone's picture) */
    a = (Said){ 0 };
    imm.hold = "/thumbnail";
    immich_next(w.im, on_done, &a);
    CHECK(waited(&imm.nheld, 1), "one more on its way");
    CHECK(immich_forget(w.im) == 0 && !cJSON_GetObjectItem(cfg, "immich"), "the album is forgotten");
    CHECK(immich_album(w.im) == NULL, "it has no name then");
    let_go();
    CHECK(waited(&a.times, 1) && a.why[0], "what was on its way is dropped");
    turn(50);
    CHECK(changes == 3 && !cJSON_GetObjectItem(cfg, "immich"), "and doesn't come back");
    CHECK(!strcmp(next(w.im), "no album"), "no next picture without an album");
    CHECK(immich_forget(w.im) == 0, "forgetting nothing");

    /* What was saved meanwhile stays */
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), ""), "an album again");
    imm.hold = "/thumbnail";
    immich_next(w.im, on_done, &c);
    CHECK(waited(&imm.nheld, 1), "the next is on its way");
    cJSON_AddStringToObject(cfg, "meanwhile", "kept");
    let_go();
    CHECK(waited(&c.times, 1) && cJSON_GetObjectItem(cfg, "meanwhile") && !strcmp(saved_str("key"), KEY), "config.json is read again before it's written");

    /* The service stops with one on its way */
    a = (Said){ 0 };
    imm.hold = "/thumbnail";
    immich_next(w.im, on_done, &a);
    CHECK(waited(&imm.nheld, 1), "the last is on its way");
    leave(&w);
    CHECK(a.times == 1, "and whoever waited is told");
}

static void test_cant_keep(void)
{
    World w = world();
    cant_write = 1;
    CHECK(strcmp(use(w.im, link_to("/share/" KEY)), "") != 0 && !wallpaper_is_set(w.wall) && changes == 0, "a config.json that can't be written: no picture either");
    cant_write = 0;
    CHECK(!strcmp(use(w.im, link_to("/share/" KEY)), ""), "now it can");
    char first[64], file[128];
    snprintf(first, sizeof first, "%s", saved_str("asset"));
    CHECK(chmod(w.dir, 0500) == 0, "a folder that takes no file");
    if (access(w.dir, W_OK) != 0) { /* (root writes all the same) */
        CHECK(strcmp(next(w.im), "") != 0, "the picture can't be kept");
        CHECK(!strcmp(saved_str("asset"), first) && changes == 1, "the album is as it was");
    }
    chmod(w.dir, 0700);
    cant_write = 1;
    CHECK(immich_forget(w.im) == -1, "an album that can't be forgotten says so");
    cant_write = 0;
    cant_read = 1;
    CHECK(immich_look(w.im) == 1, "a config.json that can't be read now may have one: it's looked at again");
    CHECK(immich_forget(w.im) == -1, "and it can't be said to be forgotten");
    cant_read = 0;
    CHECK(immich_look(w.im) == 1 && saved("key"), "it's still there");
    snprintf(file, sizeof file, "%s/wallpaper.jpg", w.dir);
    CHECK(access(file, R_OK) == 0, "the picture is still there");
    leave(&w);
}

static void test_log(void)
{
    char *text = read_file_all(log_file, 1 << 20, NULL);
    CHECK(text && strstr(text, "immich: no new picture"), "the log says what went wrong");
    CHECK(text && !strstr(text, KEY) && !strstr(text, "our walls") && !strstr(text, "our%20walls"), "without the link");
    CHECK(text && !strstr(text, "127.0.0.1") && !strstr(text, "lake") && !strstr(text, "Winter"), "the server or the album's name");
    free(text);
}

int main(void)
{
    int fd = mkstemp(log_file);
    if (fd >= 0) close(fd);
    log_init(log_file);
    util_set_clock_fn(the_clock);
    setenv("TZ", "UTC0", 1);
    test_link();
    test_step();
    test_due();

    loop = loop_new();
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, immich, NULL);
    CHECK(srv != NULL, "the stand-in server");
    port = http_server_port(srv);
    test_use();
    test_round();
    test_start_anywhere();
    test_unfit();
    test_one_photo();
    test_by_itself();
    test_failing();
    test_late();
    test_cant_keep();
    test_log();
    http_server_stop(srv);
    loop_free(loop);
    cJSON_Delete(cfg);
    char before[80];
    snprintf(before, sizeof before, "%s.1", log_file);
    unlink(log_file);
    unlink(before);

    if (fails) {
        fprintf(stderr, "%d of %d checks failed\n", fails, checks);
        return 1;
    }
    printf("immich: %d checks passed\n", checks);
    return 0;
}

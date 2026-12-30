/* Home+ native service: unit tests for wallpaper.{c,h}: what's taken as a picture, saving, removing, and cut(). */
#include "wallpaper.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#include "lang.h"
#include "util.h"

static int checks, fails;

#define CHECK(cond, msg)                                                    \
    do {                                                                    \
        checks++;                                                           \
        if (!(cond)) {                                                      \
            fails++;                                                        \
            fprintf(stderr, "FAIL [%s:%d]: %s\n", __FILE__, __LINE__, msg); \
        }                                                                   \
    } while (0)

/* A JPEG as far as its header goes: w x h, with a frame header of that marker (0xc0: baseline), so many parts of so
 * many bits, and some picture data. No decoder would show it: the service has none, and reads no further. */
typedef struct {
    int marker, parts, bits, no_end;
    size_t fill;
} Kind;

static const Kind BASELINE = { .marker = 0xc0, .parts = 3, .bits = 8, .fill = 64 };

static uint8_t *jpeg(int w, int h, Kind k, size_t *len)
{
    static const uint8_t head[] = { 0xff, 0xd8, 0xff, 0xe0, 0x00, 0x10, 'J', 'F', 'I', 'F', 0, 1, 1, 0, 0, 1, 0, 1, 0, 0 };
    static const uint8_t scan[] = { 0xff, 0xda, 0x00, 0x08, 0x01, 0x01, 0x00, 0x00, 0x3f, 0x00 };
    size_t fl = 8 + (size_t)k.parts * 3, n = sizeof head + 2 + fl + sizeof scan + k.fill + (k.no_end ? 0 : 2);
    uint8_t *b = calloc(1, n);
    if (!b) exit(1);
    uint8_t *q = b;
    memcpy(q, head, sizeof head);
    q += sizeof head;
    *q++ = 0xff;
    *q++ = (uint8_t)k.marker;
    q[0] = (uint8_t)(fl >> 8);
    q[1] = (uint8_t)fl;
    q[2] = (uint8_t)k.bits;
    q[3] = (uint8_t)(h >> 8);
    q[4] = (uint8_t)h;
    q[5] = (uint8_t)(w >> 8);
    q[6] = (uint8_t)w;
    q[7] = (uint8_t)k.parts;
    q += fl;
    memcpy(q, scan, sizeof scan);
    q += sizeof scan;
    memset(q, 0x55, k.fill);
    q += k.fill;
    if (!k.no_end) {
        *q++ = 0xff;
        *q++ = 0xd9;
    }
    *len = n;
    return b;
}

static int size_of(int w, int h, Kind k, int *ow, int *oh)
{
    size_t len;
    uint8_t *b = jpeg(w, h, k, &len);
    int r = wallpaper_jpeg_size(b, len, ow, oh);
    free(b);
    return r;
}

static void test_jpeg_size(void)
{
    int w = 0, h = 0;
    Kind k = BASELINE;
    CHECK(size_of(1920, 1080, k, &w, &h) && w == 1920 && h == 1080, "baseline");
    k.marker = 0xc2;
    CHECK(size_of(1280, 720, k, &w, &h) && w == 1280 && h == 720, "progressive");
    k.marker = 0xc1;
    CHECK(size_of(640, 360, k, &w, &h) && w == 640 && h == 360, "extended sequential");
    k = BASELINE;
    k.parts = 1;
    CHECK(size_of(800, 450, k, &w, &h) && w == 800 && h == 450, "grey");
    k = BASELINE;
    k.marker = 0xc3;
    CHECK(!size_of(800, 450, k, &w, &h), "lossless");
    k.marker = 0xc9;
    CHECK(!size_of(800, 450, k, &w, &h), "arithmetic coding");
    k = BASELINE;
    k.bits = 12;
    CHECK(!size_of(800, 450, k, &w, &h), "12 bits a sample");
    k = BASELINE;
    k.parts = 4;
    CHECK(!size_of(800, 450, k, &w, &h), "CMYK");
    CHECK(!size_of(0, 450, BASELINE, &w, &h), "no width");
    CHECK(!size_of(800, 0, BASELINE, &w, &h), "no height");
    k = BASELINE;
    k.no_end = 1;
    CHECK(!size_of(800, 450, k, &w, &h), "cut short: no end marker");

    size_t len;
    uint8_t *b = jpeg(800, 450, BASELINE, &len);
    CHECK(!wallpaper_jpeg_size(b, 30, &w, &h), "cut short");
    CHECK(wallpaper_jpeg_size(b, len, NULL, NULL), "the sizes may not be wanted");
    static const uint8_t png[] = { 0x89, 'P', 'N', 'G', 0x0d, 0x0a, 0x1a, 0x0a, 0, 0, 0, 0x0d, 'I', 'H', 'D', 'R' };
    CHECK(!wallpaper_jpeg_size(png, sizeof png, &w, &h), "a PNG");
    static const char html[] = "<html>\xff\xd9";
    CHECK(!wallpaper_jpeg_size((const uint8_t *)html, sizeof html - 1, &w, &h), "a page");
    CHECK(!wallpaper_jpeg_size((const uint8_t *)"", 0, &w, &h) && !wallpaper_jpeg_size(NULL, 0, &w, &h), "nothing");

    /* a frame header after the picture's data began isn't one; nor one a segment's length runs past */
    static const uint8_t data_first[] = { 0xff, 0xd8, 0xff, 0xda, 0x00, 0x02 };
    uint8_t *late = malloc(sizeof data_first + len - 2);
    if (!late) exit(1);
    memcpy(late, data_first, sizeof data_first);
    memcpy(late + sizeof data_first, b + 2, len - 2);
    CHECK(!wallpaper_jpeg_size(late, sizeof data_first + len - 2, &w, &h), "a frame header after the data");
    static const uint8_t past[] = { 0xff, 0xd8, 0xff, 0xe0, 0xff, 0xff, 0x00, 0xff, 0xd9 };
    CHECK(!wallpaper_jpeg_size(past, sizeof past, &w, &h), "a length past the end");
    free(late);
    free(b);
}

static int cut_is(int w, int h, int sx, int sy, int sw, int sh, int ow, int oh)
{
    int c[6];
    if (!wallpaper_cut(w, h, c)) return 0;
    return c[0] == sx && c[1] == sy && c[2] == sw && c[3] == sh && c[4] == ow && c[5] == oh;
}

static void test_cut(void)
{
    int c[6];
    CHECK(cut_is(1920, 1080, 0, 0, 1920, 1080, 1920, 1080), "the screen's own size");
    CHECK(cut_is(4032, 3024, 0, 378, 4032, 2268, 1920, 1080), "a phone's photo, held sideways");
    CHECK(cut_is(3024, 4032, 0, 1165, 3024, 1701, 1920, 1080), "and upright: a band across its middle");
    CHECK(cut_is(8064, 6048, 0, 756, 8064, 4536, 1920, 1080), "48 megapixels");
    CHECK(cut_is(5000, 1000, 1611, 0, 1778, 1000, 1778, 1000), "a panorama: its middle, at its own height");
    CHECK(cut_is(1280, 720, 0, 0, 1280, 720, 1280, 720), "a small one stays small");
    CHECK(cut_is(1000, 1000, 0, 218, 1000, 563, 1000, 563), "a half goes up");
    CHECK(!wallpaper_cut(600, 600, c), "too small for a TV");
    CHECK(!wallpaper_cut(640, 300, c), "too short");
    CHECK(!wallpaper_cut(0, 0, c), "nothing");

    static const int sizes[][2] = { { 1921, 1081 }, { 3840, 2160 }, { 2000, 1125 }, { 1919, 1079 }, { 7, 100000 },
                                    { 100000, 7 }, { 4096, 2304 } };
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        int w = sizes[i][0], h = sizes[i][1];
        if (!wallpaper_cut(w, h, c)) continue;
        CHECK(c[4] <= 1920 && c[5] <= 1080 && c[4] <= c[2] && c[5] <= c[3], "no larger than the screen, or than itself");
        CHECK(c[0] >= 0 && c[1] >= 0 && c[0] + c[2] <= w && c[1] + c[3] <= h, "inside the picture");
        double d = (double)c[2] / c[3] - 16.0 / 9.0;
        CHECK(d < 0.01 && d > -0.01, "the screen's shape");
    }
}

/* The page's script cuts with the text of the function: run it, and see that it says what wallpaper_cut() does. */
static void test_cut_text(void)
{
    const char *js = wallpaper_cut_js();
    CHECK(strncmp(js, "function cut(w, h) {", 20) == 0 && !strstr(js, "=>") && !strstr(js, "const ") &&
          !strstr(js, "let ") && !strchr(js, '`'), "a function on its own, with nothing an old phone's browser lacks");
    if (system("node --version >/dev/null 2>&1") != 0) {
        printf("  skipped: no node, so the page's cut() isn't run\n");
        return;
    }

    static const int edges[] = { 0, 1, 359, 360, 361, 539, 540, 639, 640, 641, 648, 720, 1000, 1079, 1080, 1081, 1125,
                                 1279, 1280, 1281, 1288, 1600, 1778, 1919, 1920, 1921, 2000, 2160, 2304, 3024, 3840,
                                 4032, 4040, 4096, 6000, 8064, 9999, 100000 };
    enum { NE = sizeof edges / sizeof edges[0], EXTRA = 3000, N = NE * NE + EXTRA };
    static int sizes[N][2];
    int n = 0;
    for (int i = 0; i < NE; i++)
        for (int j = 0; j < NE; j++, n++) {
            sizes[n][0] = edges[i];
            sizes[n][1] = edges[j];
        }
    uint32_t seed = 1;
    for (int i = 0; i < EXTRA; i++, n++) {
        for (int k = 0; k < 2; k++) {
            seed = seed * 1103515245u + 12345u;
            sizes[n][k] = (int)((seed >> 8) % 9000);
        }
    }

    char dir[] = "/tmp/homeplus-wallpaper-cut-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    char path[256], cmd[300];
    snprintf(path, sizeof path, "%s/cut.js", dir);
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, js);
    sb_puts(&sb, "\n[");
    for (int i = 0; i < n; i++) sb_printf(&sb, "[%d,%d],", sizes[i][0], sizes[i][1]);
    sb_puts(&sb, "].forEach(function (s) {\n"
                 "  var c = cut(s[0], s[1]);\n"
                 "  console.log(c ? [c.sx, c.sy, c.sw, c.sh, c.w, c.h].join(' ') : 'none');\n"
                 "});\n");
    CHECK(write_file_atomic(path, sb.data, sb.len, 0600) == 0, "script written");
    sb_free(&sb);

    snprintf(cmd, sizeof cmd, "node '%s'", path);
    FILE *f = popen(cmd, "r");
    CHECK(f != NULL, "node runs");
    int lines = 0, differ = 0;
    char line[128];
    while (f && lines < n && fgets(line, sizeof line, f)) {
        line[strcspn(line, "\n")] = '\0';
        int c[6];
        char mine[128] = "none";
        if (wallpaper_cut(sizes[lines][0], sizes[lines][1], c))
            snprintf(mine, sizeof mine, "%d %d %d %d %d %d", c[0], c[1], c[2], c[3], c[4], c[5]);
        if (strcmp(mine, line) != 0 && differ++ < 5)
            fprintf(stderr, "cut(%d, %d): the page's %s, ours %s\n", sizes[lines][0], sizes[lines][1], line, mine);
        lines++;
    }
    CHECK(f && pclose(f) == 0 && lines == n, "node answered for every size");
    CHECK(differ == 0, "the same answers");
    rm_rf(dir);
}

static int changes;
static void on_changed(void *ctx)
{
    (void)ctx;
    changes++;
}

static Wallpaper *make(const char *dir)
{
    WallpaperOpts o = { .dir = dir, .changed = on_changed };
    Wallpaper *w = wallpaper_new(&o);
    if (!w) exit(1);
    return w;
}

static char path_buf[64];
/* The status' path, "" for none (the whole status is checked here). */
static const char *status_path(Wallpaper *w)
{
    cJSON *s = wallpaper_status(w);
    const char *p = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "path"));
    cJSON *set = cJSON_GetObjectItemCaseSensitive(s, "set");
    snprintf(path_buf, sizeof path_buf, "%s", p ? p : "?");
    CHECK(cJSON_GetArraySize(s) == 2 && cJSON_IsBool(set) && cJSON_IsTrue(set) == (path_buf[0] != '\0'),
          "status is {set, path}");
    CHECK(cJSON_IsTrue(set) == !!wallpaper_is_set(w), "is_set agrees");
    cJSON_Delete(s);
    return path_buf;
}

static int is_version_path(const char *p)
{
    if (strncmp(p, "/wallpaper/", 11) != 0 || strlen(p) != 27) return 0;
    return strspn(p + 11, "0123456789abcdef") == 16;
}

static int count_entries(const char *dir)
{
    char cmd[300];
    snprintf(cmd, sizeof cmd, "ls -A '%s' | wc -l", dir);
    FILE *f = popen(cmd, "r");
    int n = -1;
    if (f) {
        if (fscanf(f, "%d", &n) != 1) n = -1;
        pclose(f);
    }
    return n;
}

static void test_none(const char *dir)
{
    Wallpaper *w = make(dir);
    changes = 0;
    CHECK(status_path(w)[0] == '\0', "none to start with");
    size_t n = 7;
    CHECK(wallpaper_read(w, "0123456789abcdef", &n) == NULL && n == 0, "nothing to read");
    CHECK(wallpaper_read(w, "", &n) == NULL && wallpaper_read(w, NULL, &n) == NULL, "nor without a version");
    CHECK(wallpaper_remove(w) == 0 && changes == 0, "removing none changes nothing");
    CHECK(status_path(w)[0] == '\0', "and there's still none");
    wallpaper_free(w);
}

static void test_save_and_remove(const char *dir)
{
    Wallpaper *w = make(dir);
    changes = 0;
    size_t len1, len2;
    uint8_t *first = jpeg(1920, 1080, BASELINE, &len1);
    Kind k = BASELINE;
    k.fill = 99;
    uint8_t *second = jpeg(1280, 720, k, &len2);

    CHECK(wallpaper_save(w, first, len1) == NULL, "saved");
    char p1[64], p2[64], file[300];
    snprintf(p1, sizeof p1, "%s", status_path(w));
    CHECK(is_version_path(p1) && changes == 1, "a version of its own");
    char hex[41];
    sha1_hex(first, len1, hex);
    CHECK(strncmp(p1 + 11, hex, 16) == 0, "its hash");
    CHECK(count_entries(dir) == 1, "nothing but the file");
    snprintf(file, sizeof file, "%s/wallpaper.jpg", dir);
    struct stat st;
    CHECK(stat(file, &st) == 0 && (st.st_mode & 0777) == 0600, "root's only");
    size_t n = 0;
    char *kept = read_file_all(file, 1 << 20, &n);
    CHECK(kept && n == len1 && memcmp(kept, first, n) == 0, "as it came");
    free(kept);

    uint8_t *got = wallpaper_read(w, p1 + 11, &n);
    CHECK(got && n == len1 && memcmp(got, first, n) == 0, "read by its version");
    free(got);

    Wallpaper *again = make(dir);
    CHECK(strcmp(status_path(again), p1) == 0, "a service started again finds it, under the same version");
    wallpaper_free(again);

    /* another picture: another address, and the one before answers nothing */
    CHECK(wallpaper_save(w, second, len2) == NULL && changes == 2, "another");
    snprintf(p2, sizeof p2, "%s", status_path(w));
    CHECK(is_version_path(p2) && strcmp(p1, p2) != 0, "another address");
    CHECK(wallpaper_read(w, p1 + 11, &n) == NULL, "the one before answers nothing");
    got = wallpaper_read(w, p2 + 11, &n);
    CHECK(got && n == len2 && memcmp(got, second, n) == 0, "the new one");
    free(got);

    CHECK(wallpaper_remove(w) == 0 && changes == 3, "removed");
    CHECK(status_path(w)[0] == '\0' && count_entries(dir) == 0, "gone from the TV");
    CHECK(wallpaper_read(w, p2 + 11, &n) == NULL, "and not handed out");
    free(first);
    free(second);
    wallpaper_free(w);
}

/* Each person's is a file of their own: someone new has the one there was, until either changes theirs. */
static void test_people(const char *dir)
{
    Wallpaper *w = make(dir);
    size_t len1, len2;
    Kind k = BASELINE;
    k.fill = 99;
    uint8_t *first = jpeg(1920, 1080, BASELINE, &len1), *second = jpeg(1280, 720, k, &len2);
    char p1[64];
    wallpaper_person_new(w, "3", "1");
    CHECK(count_entries(dir) == 0, "none to start with: nor has someone new");
    wallpaper_person(w, "1");
    CHECK(wallpaper_save(w, first, len1) == NULL, "saved");
    snprintf(p1, sizeof p1, "%s", status_path(w));
    wallpaper_person_new(w, "2", "1");
    wallpaper_person_new(w, "2", "1");
    changes = 0;
    wallpaper_person(w, "2");
    CHECK(strcmp(status_path(w), p1) == 0 && count_entries(dir) == 2, "the same picture, under their name");
    CHECK(wallpaper_save(w, second, len2) == NULL && strcmp(status_path(w), p1) != 0, "another of their own");
    wallpaper_person(w, "1");
    CHECK(strcmp(status_path(w), p1) == 0, "leaves the first one's");
    CHECK(wallpaper_remove(w) == 0 && status_path(w)[0] == '\0', "removed");
    wallpaper_person(w, "2");
    CHECK(status_path(w)[0] != '\0', "and theirs is still there");
    wallpaper_person_gone(w, "2");
    CHECK(count_entries(dir) == 1, "not taken from whoever is in use");
    wallpaper_person(w, "1");
    wallpaper_person_gone(w, "2");
    CHECK(count_entries(dir) == 0 && changes == 2, "gone with them; a switch isn't a change");
    free(first);
    free(second);
    wallpaper_free(w);
}

/* A picture turned down, and why: said on the phone, so it can be in its language. */
static int turned_down(Wallpaper *w, const void *data, size_t len, const char *why)
{
    LangProblem *p = wallpaper_save(w, data, len);
    int ok = p && strcmp(problem_message(p), why) == 0;
    char *said = p ? lang_shown(p) : NULL;
    ok = ok && said && strcmp(said, why) == 0;
    free(said);
    problem_free(p);
    return ok;
}

static void test_turned_down(const char *dir)
{
    Wallpaper *w = make(dir);
    changes = 0;
    size_t len;
    uint8_t *b = jpeg(1920, 1080, BASELINE, &len);
    CHECK(wallpaper_save(w, b, len) == NULL, "one there");
    free(b);
    char kept[64];
    snprintf(kept, sizeof kept, "%s", status_path(w));

    Kind k = BASELINE;
    b = jpeg(1921, 1080, k, &len);
    CHECK(turned_down(w, b, len, "The picture is too large"), "one pixel wider");
    free(b);
    b = jpeg(1920, 1081, k, &len);
    CHECK(turned_down(w, b, len, "The picture is too large"), "one pixel taller");
    free(b);
    b = jpeg(4032, 3024, k, &len);
    CHECK(turned_down(w, b, len, "The picture is too large"), "a photo as the phone keeps it");
    free(b);
    k.fill = WALLPAPER_MAX_BYTES;
    b = jpeg(1920, 1080, k, &len);
    CHECK(turned_down(w, b, len, "The picture is too large"), "too many bytes");
    free(b);
    CHECK(turned_down(w, "GIF89a", 6, "That isn\xE2\x80\x99t a JPEG picture"), "a GIF");
    k = BASELINE;
    k.marker = 0xc9;
    b = jpeg(1920, 1080, k, &len);
    CHECK(turned_down(w, b, len, "That isn\xE2\x80\x99t a JPEG picture"), "a kind the launcher can't open");
    free(b);
    k = BASELINE;
    k.no_end = 1;
    b = jpeg(1920, 1080, k, &len);
    CHECK(turned_down(w, b, len, "That isn\xE2\x80\x99t a JPEG picture"), "cut short");
    free(b);
    CHECK(turned_down(w, "", 0, "No picture arrived"), "nothing");
    CHECK(turned_down(w, NULL, 0, "No picture arrived"), "no body at all");
    CHECK(strcmp(status_path(w), kept) == 0 && changes == 1, "the one there stays");
    wallpaper_free(w);

    /* and one that can't be written */
    Wallpaper *nowhere = make("/nonexistent-homeplus-wallpaper");
    changes = 0;
    b = jpeg(1280, 720, BASELINE, &len);
    LangProblem *p = wallpaper_save(nowhere, b, len);
    CHECK(p != NULL && changes == 0, "a folder that isn't there");
    CHECK(status_path(nowhere)[0] == '\0', "nothing is there");
    problem_free(p);
    free(b);
    wallpaper_free(nowhere);
}

static void put(const char *file, const void *data, size_t len)
{
    CHECK(write_file_atomic(file, data, len, 0600) == 0, "file put");
}

static void test_what_isnt_one(const char *dir)
{
    char file[300];
    snprintf(file, sizeof file, "%s/wallpaper.jpg", dir);
    put(file, "not a picture", 13);
    Wallpaper *w = make(dir);
    CHECK(status_path(w)[0] == '\0', "a file in its place that isn't one counts as none");
    wallpaper_free(w);
    size_t len;
    uint8_t *b = jpeg(4032, 3024, BASELINE, &len);
    put(file, b, len);
    free(b);
    w = make(dir);
    CHECK(status_path(w)[0] == '\0', "nor one larger than an album's may be");
    wallpaper_free(w);
    Kind k = BASELINE;
    k.fill = WALLPAPER_ALBUM_BYTES;
    b = jpeg(1920, 1080, k, &len);
    put(file, b, len);
    free(b);
    w = make(dir);
    CHECK(status_path(w)[0] == '\0', "nor one with too many bytes");
    wallpaper_free(w);

    /* changed under a running service: its version no longer names what's there */
    b = jpeg(1920, 1080, BASELINE, &len);
    put(file, b, len);
    free(b);
    w = make(dir);
    CHECK(is_version_path(status_path(w)), "there");
    char v[32];
    snprintf(v, sizeof v, "%s", status_path(w) + 11);
    b = jpeg(1280, 720, BASELINE, &len);
    put(file, b, len);
    free(b);
    size_t n;
    CHECK(wallpaper_read(w, v, &n) == NULL, "another picture than the version asked for");
    unlink(file);
    CHECK(wallpaper_read(w, v, &n) == NULL, "gone");
    CHECK(status_path(w)[0] == '\0', "and looked for again");
    wallpaper_free(w);
}

/* An album's picture comes as its server makes it: larger than a phone's, though not than what the launcher opens. */
static void test_album(const char *dir)
{
    static const struct { int w, h; WallpaperFit fit; } sizes[] = {
        { 1920, 1440, WALLPAPER_FITS }, { 2560, 1440, WALLPAPER_FITS }, { 3840, 2160, WALLPAPER_FITS }, { 640, 360, WALLPAPER_FITS },
        { 1440, 2560, WALLPAPER_FITS }, { 3841, 2160, WALLPAPER_TOO_LARGE }, { 6480, 1440, WALLPAPER_TOO_LARGE }, { 8193, 700, WALLPAPER_TOO_LARGE },
        { 8192, 1012, WALLPAPER_FITS }, { 500, 300, WALLPAPER_TOO_SMALL }, { 5000, 300, WALLPAPER_TOO_SMALL }, { 639, 1000, WALLPAPER_TOO_SMALL }
    };
    size_t len, before_len;
    for (size_t i = 0; i < sizeof sizes / sizeof sizes[0]; i++) {
        uint8_t *b = jpeg(sizes[i].w, sizes[i].h, BASELINE, &len);
        char what[64];
        snprintf(what, sizeof what, "%dx%d", sizes[i].w, sizes[i].h);
        CHECK(wallpaper_album_fit(b, len) == sizes[i].fit, what);
        free(b);
    }
    CHECK(wallpaper_album_fit("RIFF....WEBPVP8 ", 16) == WALLPAPER_NOT_JPEG && wallpaper_album_fit(NULL, 0) == WALLPAPER_NOT_JPEG, "no JPEG");
    Kind k = BASELINE;
    k.fill = WALLPAPER_ALBUM_BYTES;
    uint8_t *b = jpeg(1920, 1440, k, &len);
    CHECK(wallpaper_album_fit(b, len) == WALLPAPER_TOO_LARGE, "too many bytes");
    free(b);

    Wallpaper *w = make(dir);
    changes = 0;
    k.fill = WALLPAPER_MAX_BYTES; /* (more than a phone may send) */
    uint8_t *before = jpeg(2560, 1440, k, &before_len);
    CHECK(wallpaper_save_album(w, before, before_len) == NULL && changes == 1, "kept, and told");
    char v[32];
    snprintf(v, sizeof v, "%s", status_path(w) + 11);
    b = jpeg(6480, 1440, BASELINE, &len);
    LangProblem *why = wallpaper_save_album(w, b, len);
    CHECK(why != NULL && changes == 1, "one that doesn't fit is turned down");
    problem_free(why);
    free(b);
    wallpaper_free(w);
    w = make(dir); /* (as after a restart) */
    size_t n = 0;
    b = wallpaper_read(w, v, &n);
    CHECK(b && n == before_len && !memcmp(b, before, n), "the one before stays, and is there after a restart");
    free(b);
    CHECK(turned_down(w, before, before_len, "The picture is too large"), "from a phone it would be too large still");
    free(before);
    CHECK(wallpaper_remove(w) == 0, "removed");
    wallpaper_free(w);
}

/* With no folder given it's the config's. (The first to ask for it sets it, so this runs before anything else.) */
static void test_config_folder(const char *dir)
{
    setenv("HOMEPLUS_CONFIG_DIR", dir, 1);
    Wallpaper *w = make(NULL);
    size_t len;
    uint8_t *b = jpeg(1280, 720, BASELINE, &len);
    CHECK(wallpaper_save(w, b, len) == NULL, "saved");
    free(b);
    char file[300];
    snprintf(file, sizeof file, "%s/wallpaper.jpg", dir);
    CHECK(access(file, R_OK) == 0, "beside config.json");
    CHECK(wallpaper_remove(w) == 0 && access(file, R_OK) != 0, "removed");
    wallpaper_free(w);
}

int main(void)
{
    char dir[] = "/tmp/homeplus-wallpaper-test-XXXXXX", cfg[] = "/tmp/homeplus-wallpaper-cfg-XXXXXX";
    if (!mkdtemp(dir) || !mkdtemp(cfg)) return 1;
    test_config_folder(cfg);
    test_jpeg_size();
    test_cut();
    test_cut_text();
    test_none(dir);
    test_save_and_remove(dir);
    test_people(dir);
    test_turned_down(dir);
    test_what_isnt_one(dir);
    test_album(dir);
    rm_rf(dir);
    rm_rf(cfg);
    printf("wallpaper_test: %d checks, %d failed\n", checks, fails);
    return fails ? 1 : 0;
}

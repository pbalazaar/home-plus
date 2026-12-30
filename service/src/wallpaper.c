/* Home+ native service: the owner's wallpaper. See wallpaper.h. */
#include "wallpaper.h"
#include "people.h"
#include "util.h"

#include <errno.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#define MAX_W 1920
#define MAX_H 1080
#define MIN_W 640 /* a smaller picture would be a blur behind the apps */
#define MIN_H 360
#define ALBUM_SIDE   8192          /* an album's, whose server doesn't cut it: what the launcher opens (native/src/net.c), */
#define ALBUM_PIXELS (3840 * 2160) /* ...and no more pixels than the largest artwork it opens has (33 MB decoded) */

struct Wallpaper {
    char *dir; /* NULL: config_dir_path(), looked up when it's needed */
    void (*changed)(void *ctx);
    void *ctx;
    char person[16];  /* whose it is; "": the first one's */
    char version[17]; /* the one there, as last looked at; "" for none */
    int looked;       /* it has been looked for */
};

/* cut(), which the keys page writes into its script so that the phone's canvas cuts as wallpaper_cut() does. */
static const char CUT_JS[] =
    "function cut(w, h) {\n"
    "  var W = 1920, H = 1080, MIN_W = 640, MIN_H = 360;\n"
    "  var wide = w * H > h * W; /* wider than the screen's shape: its height is kept whole */\n"
    "  var sw = wide ? Math.round(h * W / H) : w, sh = wide ? h : Math.round(w * H / W);\n"
    "  if (!(sw >= MIN_W && sh >= MIN_H)) return null;\n"
    "  return { sx: Math.floor((w - sw) / 2), sy: Math.floor((h - sh) / 2), sw: sw, sh: sh, w: Math.min(W, sw), "
    "h: Math.min(H, sh) };\n"
    "}";

const char *wallpaper_cut_js(void)
{
    return CUT_JS;
}

/* JavaScript's Math.round for a positive number: a half goes up. */
static double round_up(double v)
{
    return floor(v + 0.5);
}

int wallpaper_cut(int w, int h, int out[6])
{
    int wide = (int64_t)w * MAX_H > (int64_t)h * MAX_W;
    double sw = wide ? round_up((double)h * MAX_W / MAX_H) : w;
    double sh = wide ? h : round_up((double)w * MAX_H / MAX_W);
    if (!(sw >= MIN_W && sh >= MIN_H)) return 0;
    out[0] = (int)floor((w - sw) / 2);
    out[1] = (int)floor((h - sh) / 2);
    out[2] = (int)sw;
    out[3] = (int)sh;
    out[4] = sw < MAX_W ? (int)sw : MAX_W;
    out[5] = sh < MAX_H ? (int)sh : MAX_H;
    return 1;
}

int wallpaper_jpeg_size(const uint8_t *buf, size_t len, int *w, int *h)
{
    if (!buf || len < 4 || buf[0] != 0xff || buf[1] != 0xd8) return 0;
    if (buf[len - 2] != 0xff || buf[len - 1] != 0xd9) return 0; /* (cut short) */
    for (size_t i = 2; i + 4 <= len;) {
        if (buf[i] != 0xff) return 0;
        unsigned marker = buf[i + 1];
        if (marker == 0xff) { i++; continue; }
        if (marker == 0x01 || (marker >= 0xd0 && marker <= 0xd8)) { i += 2; continue; }
        if (marker == 0xd9 || marker == 0xda) return 0;
        size_t n = (size_t)buf[i + 2] << 8 | buf[i + 3];
        if (n < 2 || i + 2 + n > len) return 0;
        if (marker >= 0xc0 && marker <= 0xcf && marker != 0xc4 && marker != 0xc8 && marker != 0xcc) { /* a frame */
            if (marker > 0xc2 || n < 8 || buf[i + 4] != 8) return 0;
            int height = buf[i + 5] << 8 | buf[i + 6], width = buf[i + 7] << 8 | buf[i + 8], parts = buf[i + 9];
            if (!width || !height || (parts != 1 && parts != 3)) return 0;
            if (w) *w = width;
            if (h) *h = height;
            return 1;
        }
        i += 2 + n;
    }
    return 0;
}

static void hash_of(const void *data, size_t len, char out[17])
{
    char hex[41];
    sha1_hex(data, len, hex);
    memcpy(out, hex, 16);
    out[16] = '\0';
}

/* The first person's is the one there was before anyone else */
static int person_path(const Wallpaper *w, const char *id, char *out, size_t cap)
{
    int first = !*id || !strcmp(id, PEOPLE_FIRST);
    const char *dir = w->dir ? w->dir : config_dir_path();
    if (!dir) return -1;
    int n = snprintf(out, cap, "%s/wallpaper%s%s.jpg", dir, first ? "" : "-", first ? "" : id);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

static int file_path(const Wallpaper *w, char *out, size_t cap)
{
    return person_path(w, w->person, out, cap);
}

static int album_size(int w, int h)
{
    return w <= ALBUM_SIDE && h <= ALBUM_SIDE && (int64_t)w * h <= ALBUM_PIXELS;
}

WallpaperFit wallpaper_album_fit(const void *data, size_t len)
{
    int w = 0, h = 0, cut[6];
    if (!wallpaper_jpeg_size(data, len, &w, &h)) return WALLPAPER_NOT_JPEG;
    if (len > WALLPAPER_ALBUM_BYTES || !album_size(w, h)) return WALLPAPER_TOO_LARGE;
    return wallpaper_cut(w, h, cut) ? WALLPAPER_FITS : WALLPAPER_TOO_SMALL;
}

/* The file, if it's a picture the launcher opens; NULL if not. Read each time: it may have changed under us. */
static uint8_t *load(const Wallpaper *w, size_t *len)
{
    char path[2048];
    struct stat st;
    if (file_path(w, path, sizeof path) < 0 || stat(path, &st) < 0 || !S_ISREG(st.st_mode) ||
        st.st_size > WALLPAPER_ALBUM_BYTES)
        return NULL;
    size_t n = 0;
    uint8_t *buf = (uint8_t *)read_file_all(path, WALLPAPER_ALBUM_BYTES, &n);
    int pw = 0, ph = 0;
    if (buf && !(wallpaper_jpeg_size(buf, n, &pw, &ph) && album_size(pw, ph))) {
        free(buf);
        buf = NULL;
    }
    if (buf) *len = n;
    return buf;
}

static const char *current(Wallpaper *w)
{
    if (!w->looked) {
        size_t n = 0;
        uint8_t *buf = load(w, &n);
        if (buf) hash_of(buf, n, w->version);
        else w->version[0] = '\0';
        free(buf);
        w->looked = 1;
    }
    return w->version;
}

Wallpaper *wallpaper_new(const WallpaperOpts *opts)
{
    Wallpaper *w = calloc(1, sizeof *w);
    if (!w) return NULL;
    if (opts) {
        if (opts->dir && !(w->dir = strdup(opts->dir))) {
            free(w);
            return NULL;
        }
        w->changed = opts->changed;
        w->ctx = opts->ctx;
    }
    return w;
}

void wallpaper_free(Wallpaper *w)
{
    if (!w) return;
    free(w->dir);
    free(w);
}

void wallpaper_person(Wallpaper *w, const char *id)
{
    snprintf(w->person, sizeof w->person, "%s", id);
    w->looked = 0;
}

/* A second name for the same file, at once and with nothing written, whatever its size: a save puts another file in a name's
 * place and leaves the other name's. A disk that has no such names gets a copy. */
void wallpaper_person_new(Wallpaper *w, const char *id, const char *from)
{
    char is[2048], to[2048];
    if (person_path(w, from, is, sizeof is) < 0 || person_path(w, id, to, sizeof to) < 0 || !strcmp(is, to)) return;
    if (unlink(to) < 0 && errno != ENOENT) return;
    if (link(is, to) == 0 || errno == ENOENT) return;
    size_t n = 0;
    char *buf = read_file_all(is, WALLPAPER_ALBUM_BYTES, &n);
    if (buf && write_file_atomic(to, buf, n, 0600) < 0) log_msg("wallpaper: not copied: %s", strerror(errno));
    free(buf);
}

void wallpaper_person_gone(Wallpaper *w, const char *id)
{
    char path[2048];
    if (strcmp(id, w->person) && person_path(w, id, path, sizeof path) == 0) unlink(path);
}

int wallpaper_is_set(Wallpaper *w)
{
    return current(w)[0] != '\0';
}

cJSON *wallpaper_status(Wallpaper *w)
{
    const char *v = current(w);
    char address[32] = "";
    if (v[0]) snprintf(address, sizeof address, "/wallpaper/%s", v);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "set", v[0] != '\0');
    cJSON_AddStringToObject(o, "path", address);
    return o;
}

static LangProblem *keep(Wallpaper *w, const void *data, size_t len, int pw, int ph)
{
    char path[2048];
    if (file_path(w, path, sizeof path) < 0) return problem_raw("No writable config directory");
    if (write_file_atomic(path, data, len, 0600) < 0) return problem_raw(strerror(errno));
    hash_of(data, len, w->version);
    w->looked = 1;
    log_msg("wallpaper: saved, %dx%d, %zu bytes", pw, ph, len);
    if (w->changed) w->changed(w->ctx);
    return NULL;
}

LangProblem *wallpaper_save(Wallpaper *w, const void *data, size_t len)
{
    int pw = 0, ph = 0;
    if (!data || !len) return problem("No picture arrived");
    if (len > WALLPAPER_MAX_BYTES) return problem("The picture is too large");
    if (!wallpaper_jpeg_size(data, len, &pw, &ph)) return problem("That isn’t a JPEG picture");
    if (pw > MAX_W || ph > MAX_H) return problem("The picture is too large");
    return keep(w, data, len, pw, ph);
}

LangProblem *wallpaper_save_album(Wallpaper *w, const void *data, size_t len)
{
    int pw = 0, ph = 0;
    if (wallpaper_album_fit(data, len) != WALLPAPER_FITS) return problem_raw("not a picture the launcher opens");
    wallpaper_jpeg_size(data, len, &pw, &ph);
    return keep(w, data, len, pw, ph);
}

int wallpaper_remove(Wallpaper *w)
{
    int had = current(w)[0] != '\0';
    char path[2048];
    if (file_path(w, path, sizeof path) < 0 || (unlink(path) < 0 && errno != ENOENT)) return -1;
    w->version[0] = '\0';
    w->looked = 1;
    if (had) {
        log_msg("wallpaper: removed");
        if (w->changed) w->changed(w->ctx);
    }
    return 0;
}

uint8_t *wallpaper_read(Wallpaper *w, const char *version, size_t *len)
{
    if (len) *len = 0;
    if (!version || !version[0] || strcmp(version, current(w)) != 0) return NULL;
    size_t n = 0;
    uint8_t *buf = load(w, &n);
    if (!buf) {
        w->looked = 0; /* gone, or no longer a picture: look again next time */
        return NULL;
    }
    char h[17];
    hash_of(buf, n, h);
    if (strcmp(h, version) != 0) {
        free(buf);
        return NULL;
    }
    if (len) *len = n;
    return buf;
}

/* Titles published by installed streaming apps for LG Home. Their content IDs
 * belong to those apps, unlike TMDB IDs, and can open a title directly.
 * 100% behavioral parity with service/recommendations.js. */
#include "recommendations.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "luna_bus.h"
#include "util.h"

#define REC_APPMGR         "luna://com.webos.applicationManager"
#define REC_CONTENTS       "luna://com.webos.service.applicationmanager/getAllContents"
#define REC_MAX_ITEMS      10
#define REC_ROWS_MS        (60LL * 1000LL)
#define REC_CAN_OPEN_MS    (3600LL * 1000LL)
#define REC_METHOD_WAIT_MS 2500
#define REC_DETAIL_WAIT_MS 3000

/* ------------------------------------------------------------------ pure helpers */

static int is_ascii_ws(unsigned char c)
{
    return c == ' ' || c == '\t' || c == '\r' || c == '\n' || c == '\v' || c == '\f';
}

static char *strdup_trimmed(const char *s)
{
    if (!s) return strdup("");
    while (*s && is_ascii_ws((unsigned char)*s)) s++;
    size_t len = strlen(s);
    while (len > 0 && is_ascii_ws((unsigned char)s[len - 1])) len--;
    char *out = malloc(len + 1);
    if (!out) return NULL;
    memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

static double json_to_num(const cJSON *item)
{
    if (!item) return 0.0;
    if (cJSON_IsNumber(item)) {
        double v = item->valuedouble;
        return isnan(v) ? 0.0 : v;
    }
    if (cJSON_IsString(item) && item->valuestring) {
        char *end = NULL;
        double v = strtod(item->valuestring, &end);
        if (end && end != item->valuestring && !isnan(v)) return v;
    }
    return 0.0;
}

static char *image_url(const cJSON *img)
{
    if (!img) return strdup("");
    if (cJSON_IsString(img)) return strdup_trimmed(img->valuestring);
    if (cJSON_IsObject(img)) {
        const char *u = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(img, "url"));
        if (u) return strdup_trimmed(u);
    }
    return strdup("");
}

typedef struct {
    double w;
    double h;
    double area;
} ImgDims;

static ImgDims image_dims(const cJSON *img)
{
    ImgDims d = { 0.0, 0.0, 0.0 };
    if (!cJSON_IsObject(img)) return d;
    double w = json_to_num(cJSON_GetObjectItemCaseSensitive(img, "width"));
    double h = json_to_num(cJSON_GetObjectItemCaseSensitive(img, "height"));
    if (w > 0.0 && h > 0.0) {
        d.w = w;
        d.h = h;
        d.area = w * h;
    }
    return d;
}

typedef struct {
    char *url;
    int small;
} CardImage;

static CardImage card_image_info(const cJSON *c)
{
    CardImage out = { NULL, 0 };
    const cJSON *i4k = cJSON_GetObjectItemCaseSensitive(c, "image_4k");
    const cJSON *istd = cJSON_GetObjectItemCaseSensitive(c, "image");

    char *u0 = image_url(i4k);
    char *u1 = image_url(istd);
    ImgDims d0 = image_dims(i4k);
    ImgDims d1 = image_dims(istd);

    int has0 = u0 && u0[0];
    int has1 = u1 && u1[0];
    if (!has0 && !has1) {
        free(u0);
        free(u1);
        out.url = strdup("");
        out.small = 0;
        return out;
    }

    int pick1 = 0;
    if (!has0) {
        pick1 = 1;
    } else if (has1 && d0.area > 0.0 && d1.area > 0.0 && d1.area > d0.area) {
        pick1 = 1;
    }

    if (pick1) {
        free(u0);
        out.url = u1;
        out.small = d1.area > 0.0 ? (d1.w < 960.0 || d1.h < 540.0) : 1; /* !is4k */
    } else {
        free(u1);
        out.url = u0;
        out.small = d0.area > 0.0 ? (d0.w < 960.0 || d0.h < 540.0) : 0; /* !is4k */
    }
    return out;
}

/* ------------------------------------------------------------------ 6 CDN URL upscalers */

/* Parse [1-9]\d{0,3} at s[0..len-1]. Returns >0 value on match, 0 on fail. */
static int parse_dim_1to4(const char *s, size_t len)
{
    if (len < 1 || len > 4 || s[0] < '1' || s[0] > '9') return 0;
    int v = 0;
    for (size_t i = 0; i < len; i++) {
        if (s[i] < '0' || s[i] > '9') return 0;
        v = v * 10 + (s[i] - '0');
    }
    return v;
}

static int is_word_or_dash(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

/* Prime Video: ._UR<w>,<h>_.(png|jpg) on m.media-amazon.com or images(-xx)?.ssl-images-amazon.com */
static char *prime_backdrop(const char *url)
{
    if (!url || strncmp(url, "https://", 8) != 0) return strdup("");
    const char *p = url + 8;
    const char *slash = strchr(p, '/');
    if (!slash) return strdup("");

    size_t hlen = (size_t)(slash - p);
    int host_ok = 0;
    if (hlen == 18 && memcmp(p, "m.media-amazon.com", 18) == 0) {
        host_ok = 1;
    } else if (hlen == 28 && memcmp(p, "images.ssl-images-amazon.com", 28) == 0) {
        host_ok = 1;
    } else if (hlen == 31 && memcmp(p, "images-", 7) == 0 &&
               p[7] >= 'a' && p[7] <= 'z' && p[8] >= 'a' && p[8] <= 'z' &&
               memcmp(p + 9, ".ssl-images-amazon.com", 22) == 0) {
        host_ok = 1;
    }
    if (!host_ok) return strdup("");

    const char *rest = NULL;
    if (strncmp(slash, "/images/S/pv-target-images/", 27) == 0) rest = slash + 27;
    else if (strncmp(slash, "/images/S/le-target-images-prod/", 32) == 0) rest = slash + 32;
    else return strdup("");

    if (strpbrk(rest, "?#") != NULL) return strdup("");

    size_t ulen = strlen(url);
    const char *ext = NULL;
    if (ulen > 5 && strcmp(url + ulen - 5, "_.png") == 0) ext = url + ulen - 5;
    else if (ulen > 5 && strcmp(url + ulen - 5, "_.jpg") == 0) ext = url + ulen - 5;
    else return strdup("");

    /* Walk backward from ext for <h>,<w> preceded by ._UR */
    const char *q = ext;
    while (q > rest && isdigit((unsigned char)q[-1])) q--;
    size_t h_len = (size_t)(ext - q);
    if (q <= rest || q[-1] != ',') return strdup("");
    const char *comma = q - 1;
    const char *w_start = comma;
    while (w_start > rest && isdigit((unsigned char)w_start[-1])) w_start--;
    size_t w_len = (size_t)(comma - w_start);
    if (w_start - rest < 5 || memcmp(w_start - 4, "._UR", 4) != 0) return strdup("");
    /* Ensure [^?#]+ before ._UR is at least 1 char (w_start - 4 > rest) */
    if (w_start - 4 <= rest) return strdup("");

    int w = parse_dim_1to4(w_start, w_len);
    int h = parse_dim_1to4(comma + 1, h_len);
    if (w <= 0 || h <= 0 || w >= 1920 || w * 9 != h * 16) return strdup("");

    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, url, (size_t)(w_start - url));
    sb_puts(&sb, "1920,1080");
    sb_puts(&sb, ext);
    return sb_take(&sb);
}

static void normalize_path_dots(const char *in, char *out, size_t cap)
{
    const char *segs[128];
    size_t slens[128];
    int nseg = 0, trailing = 0;
    const char *p = in;
    if (*p == '/') p++;
    while (*p) {
        const char *s = p;
        while (*p && *p != '/') p++;
        size_t len = (size_t)(p - s);
        trailing = (*p == '/');
        if (*p == '/') p++;
        if (len == 0 || (len == 1 && s[0] == '.')) {
            if (!*p) trailing = 1;
            continue;
        }
        if (len == 2 && s[0] == '.' && s[1] == '.') {
            if (nseg > 0) nseg--;
            if (!*p) trailing = 1;
            continue;
        }
        if (nseg < 128) {
            segs[nseg] = s;
            slens[nseg] = len;
            nseg++;
        }
    }
    size_t pos = 0;
    if (nseg == 0) {
        snprintf(out, cap, "/");
        return;
    }
    for (int i = 0; i < nseg; i++) {
        if (pos + 1 + slens[i] >= cap) break;
        out[pos++] = '/';
        memcpy(out + pos, segs[i], slens[i]);
        pos += slens[i];
    }
    if (trailing && pos + 1 < cap) out[pos++] = '/';
    out[pos] = '\0';
}

typedef int (*PathCheckFn)(const char *path, const void *arg);

static char *resized_backdrop(const char *url, int allow_http, const char *expected_host,
                              PathCheckFn check_path, const void *path_arg,
                              const char *dimension, int size)
{
    if (!url || !url[0]) return strdup("");
    ParsedUrl u;
    if (url_parse(url, &u) < 0) return strdup("");
    if (u.userinfo[0] != '\0') return strdup("");

    int is_https = strcmp(u.scheme, "https") == 0;
    int is_http = strcmp(u.scheme, "http") == 0;
    if (!is_https && !(allow_http && is_http)) return strdup("");
    if (strcmp(u.host, expected_host) != 0) return strdup("");
    /* Reject non-default explicit ports (origin check). */
    int def_port = is_https ? 443 : 80;
    if (url_effective_port(&u) != def_port) return strdup("");

    char norm_path[2048];
    normalize_path_dots(u.path, norm_path, sizeof norm_path);
    if (!check_path(norm_path, path_arg)) return strdup("");
    if (!u.query[0]) return strdup("");

    /* Count decoded query parameters matching dimension (matching URLSearchParams.getAll). */
    int count = 0;
    char single_val[64] = "";
    const char *p = u.query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        const char *eq = memchr(p, '=', len);
        size_t klen = eq ? (size_t)(eq - p) : len;
        StrBuf kb, vb;
        sb_init(&kb);
        sb_init(&vb);
        url_decode_buf(p, klen, 1, &kb);
        if (eq) url_decode_buf(eq + 1, len - klen - 1, 1, &vb);
        if (kb.data && strcmp(kb.data, dimension) == 0) {
            count++;
            if (count == 1 && vb.data) snprintf(single_val, sizeof single_val, "%s", vb.data);
        }
        sb_free(&kb);
        sb_free(&vb);
        if (!amp) break;
        p = amp + 1;
    }

    if (count != 1) return strdup("");
    int cur = parse_dim_1to4(single_val, strlen(single_val));
    if (cur <= 0 || cur >= size) return strdup("");

    /* Verbatim replacement in raw query: ([?&]<dim>=)<val>(?=&|$) */
    size_t dlen = strlen(dimension);
    size_t vlen = strlen(single_val);
    const char *match_val = NULL;
    p = u.query;
    while (*p) {
        const char *amp = strchr(p, '&');
        size_t len = amp ? (size_t)(amp - p) : strlen(p);
        if (len == dlen + 1 + vlen &&
            memcmp(p, dimension, dlen) == 0 &&
            p[dlen] == '=' &&
            memcmp(p + dlen + 1, single_val, vlen) == 0) {
            match_val = p + dlen + 1;
            break;
        }
        if (!amp) break;
        p = amp + 1;
    }
    if (!match_val) return strdup("");

    const char *hash = strchr(url, '#');
    StrBuf out;
    sb_init(&out);
    sb_printf(&out, "%s://%s%s?", u.scheme, u.host, norm_path);
    sb_append(&out, u.query, (size_t)(match_val - u.query));
    sb_printf(&out, "%d", size);
    sb_puts(&out, match_val + vlen);
    if (hash) sb_puts(&out, hash);
    return sb_take(&out);
}

static int check_lg_proxy_path(const char *path, const void *arg)
{
    const char *prefix = arg;
    return strncmp(path, prefix, strlen(prefix)) == 0;
}

static char *lg_proxy_backdrop(const char *app_id, const char *url)
{
    if (!app_id || !app_id[0] || strstr(app_id, "..") != NULL) return strdup("");
    for (const char *p = app_id; *p; p++) {
        if (!isalnum((unsigned char)*p) && *p != '.' && *p != '_' && *p != '-') return strdup("");
    }
    char prefix[512];
    snprintf(prefix, sizeof prefix, "/homeprv/%s/", app_id);
    return resized_backdrop(url, 1, "eic.imagesvc.lgtvcommon.com",
                            check_lg_proxy_path, prefix, "h", 1080);
}

static char *joyn_backdrop(const char *url, const char *thumbnail)
{
    char *lg = lg_proxy_backdrop("joyn", url);
    if ((!lg || !lg[0]) && strcmp(url ? url : "", thumbnail ? thumbnail : "") != 0) {
        free(lg);
        return strdup("");
    }

    /* /^(https:\/\/img\.joyn\.de\/ingest\/[\w-]+\/[\w-]+\.(?:jpe?g|png)\/)profile:nextgen-[a-z0-9]+-livestill-([1-9]\d{0,3})x[1-9]\d{0,3}$/ */
    const char *t = thumbnail ? thumbnail : "";
    const char *pre = "https://img.joyn.de/ingest/";
    if (strncmp(t, pre, strlen(pre)) == 0) {
        const char *p = t + strlen(pre);
        const char *s1 = p;
        while (*p && is_word_or_dash(*p)) p++;
        if (p > s1 && *p == '/') {
            p++;
            const char *s2 = p;
            while (*p && is_word_or_dash(*p)) p++;
            if (p > s2 && *p == '.') {
                const char *ext_after = NULL;
                if (strncmp(p, ".jpg/", 5) == 0) ext_after = p + 5;
                else if (strncmp(p, ".jpeg/", 6) == 0) ext_after = p + 6;
                else if (strncmp(p, ".png/", 5) == 0) ext_after = p + 5;
                if (ext_after && strncmp(ext_after, "profile:nextgen-", 16) == 0) {
                    const char *q = ext_after + 16;
                    const char *q0 = q;
                    while (*q && ((*q >= 'a' && *q <= 'z') || (*q >= '0' && *q <= '9'))) q++;
                    if (q > q0 && strncmp(q, "-livestill-", 11) == 0) {
                        q += 11;
                        const char *x = strchr(q, 'x');
                        if (x) {
                            int w = parse_dim_1to4(q, (size_t)(x - q));
                            int h = parse_dim_1to4(x + 1, strlen(x + 1));
                            if (w > 0 && h > 0 && w < 1920) {
                                free(lg);
                                StrBuf sb;
                                sb_init(&sb);
                                sb_append(&sb, t, (size_t)(ext_after - t));
                                sb_puts(&sb, "profile:nextgen-web-primarycut-1920x1080");
                                return sb_take(&sb);
                            }
                        }
                    }
                }
            }
        }
    }
    return lg;
}

static int check_disney_path(const char *path, const void *arg)
{
    (void)arg;
    const char *pre = "/ripcut-delivery/v1/disney/disco/general/";
    size_t plen = strlen(pre);
    if (strncmp(path, pre, plen) != 0) return 0;
    const char *rest = path + plen;
    const char *slash = strchr(rest, '/');
    if (!slash || slash == rest) return 0;
    return strcmp(slash, "/scale") == 0 || strcmp(slash, "/compose") == 0;
}

static char *apple_tv_backdrop(const char *url)
{
    /* /^(https:\/\/is[1-9]\d*-ssl\.mzstatic\.com\/image\/thumb\/[^?#]+\/)([1-9]\d{0,3})x([1-9]\d{0,3})(\.(?:jpe?g|png|webp))$/ */
    if (!url || strncmp(url, "https://is", 10) != 0) return strdup("");
    const char *p = url + 10;
    if (*p < '1' || *p > '9') return strdup("");
    p++;
    while (isdigit((unsigned char)*p)) p++;
    const char *host_tail = "-ssl.mzstatic.com/image/thumb/";
    if (strncmp(p, host_tail, strlen(host_tail)) != 0) return strdup("");
    const char *thumb_start = p + strlen(host_tail);
    if (strpbrk(thumb_start, "?#") != NULL) return strdup("");

    const char *last_slash = strrchr(thumb_start, '/');
    if (!last_slash || last_slash == thumb_start) return strdup("");
    const char *file = last_slash + 1;
    const char *dot = strchr(file, '.');
    if (!dot) return strdup("");
    if (strcmp(dot, ".jpg") != 0 && strcmp(dot, ".jpeg") != 0 &&
        strcmp(dot, ".png") != 0 && strcmp(dot, ".webp") != 0) {
        return strdup("");
    }
    const char *x = memchr(file, 'x', (size_t)(dot - file));
    if (!x) return strdup("");
    int w = parse_dim_1to4(file, (size_t)(x - file));
    int h = parse_dim_1to4(x + 1, (size_t)(dot - (x + 1)));
    if (w <= 0 || h <= 0 || w >= 1920) return strdup("");
    if (fabs((double)w / (double)h - 16.0 / 9.0) > 0.05) return strdup("");

    StrBuf sb;
    sb_init(&sb);
    sb_append(&sb, url, (size_t)(file - url));
    sb_puts(&sb, "1920x1080");
    sb_puts(&sb, dot);
    return sb_take(&sb);
}

static int extract_yt_vid(const char *u, char vid_out[12])
{
    const char *pre = "https://i.ytimg.com/vi/";
    size_t plen = strlen(pre);
    if (!u || strncmp(u, pre, plen) != 0) return 0;
    const char *id = u + plen;
    for (int i = 0; i < 11; i++) {
        if (!is_word_or_dash(id[i])) return 0;
    }
    if (id[11] != '/') return 0;
    const char *name = id + 12;
    if (strncmp(name, "hq", 2) == 0 || strncmp(name, "mq", 2) == 0 || strncmp(name, "sd", 2) == 0) {
        name += 2;
    }
    if (strncmp(name, "default.jpg", 11) != 0) return 0;
    char end = name[11];
    if (end != '\0' && end != '?' && end != '#') return 0;
    memcpy(vid_out, id, 11);
    vid_out[11] = '\0';
    return 1;
}

static char *youtube_backdrop(const char *url, const char *thumbnail)
{
    char vid[12];
    if (extract_yt_vid(thumbnail, vid) || extract_yt_vid(url, vid)) {
        char out[128];
        snprintf(out, sizeof out, "https://i.ytimg.com/vi/%s/maxresdefault.jpg", vid);
        return strdup(out);
    }
    return lg_proxy_backdrop("youtube.leanback.v4", url);
}

static char *larger_backdrop(const char *app_id, const char *url, const char *thumbnail)
{
    if (!app_id) return strdup("");
    if (strcmp(app_id, "amazon") == 0) return prime_backdrop(url);
    if (strcmp(app_id, "joyn") == 0) return joyn_backdrop(url, thumbnail);
    if (strcmp(app_id, "com.disney.disneyplus-prod") == 0) {
        return resized_backdrop(url, 0, "disney.images.edge.bamgrid.com",
                                check_disney_path, NULL, "width", 1920);
    }
    if (strcmp(app_id, "com.apple.appletv") == 0) return apple_tv_backdrop(url);
    if (strcmp(app_id, "youtube.leanback.v4") == 0) return youtube_backdrop(url, thumbnail);
    return lg_proxy_backdrop(app_id, url);
}

static void item_id_for(const char *app_id, const char *title, char out[45])
{
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "%s\n%s", app_id, title);
    char hex[41];
    sha1_hex(sb.data ? sb.data : "", sb.len, hex);
    sb_free(&sb);
    snprintf(out, 45, "rec:%s", hex);
}

static int is_valid_rec_id(const char *id)
{
    if (!id || strlen(id) != 44 || strncmp(id, "rec:", 4) != 0) return 0;
    for (int i = 4; i < 44; i++) {
        char c = id[i];
        if (!((c >= '0' && c <= '9') || (c >= 'a' && c <= 'f'))) return 0;
    }
    return 1;
}

static void lookup_title(const cJSON *c, char **out_title, int *out_year)
{
    const cJSON *cat = cJSON_GetObjectItemCaseSensitive(c, "catalog");
    const char *cat_title = cJSON_IsObject(cat)
        ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cat, "title")) : NULL;
    char *trimmed = cat_title ? strdup_trimmed(cat_title) : NULL;
    if (trimmed && trimmed[0]) {
        *out_title = trimmed;
    } else {
        free(trimmed);
        const char *tt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "titleText"));
        *out_title = strdup(tt ? tt : "");
    }

    *out_year = 0;
    if (cJSON_IsObject(cat)) {
        const cJSON *ry = cJSON_GetObjectItemCaseSensitive(cat, "release_year");
        const cJSON *sn = cJSON_GetObjectItemCaseSensitive(cat, "season_number");
        if (cJSON_IsNumber(ry)) {
            double v = ry->valuedouble;
            double sv = json_to_num(sn);
            if (!isnan(v) && floor(v) == v && v >= 1900.0 && v <= 2100.0 && !(sv > 1.0)) {
                *out_year = (int)v;
            }
        }
    }
}

/* Returns array of borrowed cJSON* pointers into `all`. Caller frees the pointer array. */
static const cJSON **filter_cards(const cJSON *all, const char *app_id, size_t *out_count)
{
    *out_count = 0;
    if (!cJSON_IsArray(all) || !app_id || !app_id[0]) return NULL;
    char want_lp[512];
    snprintf(want_lp, sizeof want_lp, "%s_default", app_id);

    const cJSON *row = NULL;
    int nrows = cJSON_GetArraySize(all);
    for (int i = 0; i < nrows; i++) {
        const cJSON *r = cJSON_GetArrayItem(all, i);
        const char *lp = cJSON_IsObject(r)
            ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "launchPointId")) : NULL;
        if (lp && strcmp(lp, want_lp) == 0) {
            row = r;
            break;
        }
    }
    if (!row) return NULL;
    const cJSON *contents = cJSON_GetObjectItemCaseSensitive(row, "contents");
    if (!cJSON_IsArray(contents)) return NULL;
    int n = cJSON_GetArraySize(contents);
    if (n <= 0) return NULL;

    const cJSON **list = calloc((size_t)n, sizeof *list);
    if (!list) return NULL;
    size_t cnt = 0;
    for (int i = 0; i < n; i++) {
        const cJSON *c = cJSON_GetArrayItem(contents, i);
        if (!cJSON_IsObject(c)) continue;
        const char *type = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "type"));
        if (!type || strcmp(type, "content") != 0) continue;
        const char *tt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "titleText"));
        if (!tt) continue;
        char *trm = strdup_trimmed(tt);
        int non_empty = trm && trm[0];
        free(trm);
        if (!non_empty) continue;
        const cJSON *oc = cJSON_GetObjectItemCaseSensitive(c, "onClick");
        if (!cJSON_IsObject(oc)) continue;
        const char *target = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(oc, "targetAppId"));
        const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(oc, "contentId"));
        if (!target || strcmp(target, app_id) != 0 || !cid || !cid[0]) continue;
        list[cnt++] = c;
    }
    *out_count = cnt;
    return list;
}

/* ------------------------------------------------------------------ state & Luna within() */

typedef struct SupportedEntry {
    char *app_id;
    int64_t at;
    int value;
    struct SupportedEntry *next;
} SupportedEntry;

typedef struct RowsWaiter {
    void (*cb)(const cJSON *all, void *ctx);
    void *ctx;
    struct RowsWaiter *next;
} RowsWaiter;

typedef struct LunaGuard {
    Recommendations *rec;
    LunaCallId call_id;
    LoopTimerId timer_id;
    int settled;
    void (*cb)(const cJSON *payload, void *ctx);
    void *ctx;
    struct LunaGuard *next;
} LunaGuard;

typedef struct RowsBuild {
    Recommendations *rec;
    LunaGuard *guard;
    RowsWaiter *waiters;
} RowsBuild;

typedef struct CardJob CardJob;
typedef struct FeaturedReq FeaturedReq;

struct Recommendations {
    Loop *loop;
    Tmdb *tmdb;
    ArtworkFallback *artwork_fallback;

    RecTmdbLookupFn tmdb_lookup;
    RecTmdbCancelFn tmdb_cancel;
    RecArtworkLookupFn artwork_lookup;
    RecArtworkCancelFn artwork_cancel;
    void *hook_ctx;

    SupportedEntry *supported;
    int64_t cached_rows_at;
    cJSON *cached_rows_all;
    RowsBuild *rows_building;

    LunaGuard *luna_guards;
    FeaturedReq *featured_reqs;

    int destroyed;
};

static void luna_guard_unlink(Recommendations *rec, LunaGuard *g)
{
    LunaGuard **pp = &rec->luna_guards;
    while (*pp) {
        if (*pp == g) {
            *pp = g->next;
            g->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void luna_guard_fire(LunaGuard *g, const cJSON *payload)
{
    if (g->settled) return;
    g->settled = 1;
    Recommendations *rec = g->rec;
    luna_guard_unlink(rec, g);
    if (g->timer_id) {
        loop_timer_cancel(rec->loop, g->timer_id);
        g->timer_id = 0;
    }
    if (g->call_id) {
        /* If timed out, cancel the pending Luna call so its callback never fires late. */
        if (!payload) luna_cancel(g->call_id);
        g->call_id = 0;
    }
    void (*cb)(const cJSON *, void *) = g->cb;
    void *ctx = g->ctx;
    free(g);
    if (!rec->destroyed && cb) {
        cb(payload, ctx);
    } else if (cb) {
        /* Let internal callbacks clean up their context structs without invoking user callbacks. */
        cb(NULL, ctx);
    }
}

static void on_luna_guard_reply(const cJSON *payload, void *ctx)
{
    LunaGuard *g = ctx;
    g->call_id = 0;
    luna_guard_fire(g, payload);
}

static void on_luna_guard_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    LunaGuard *g = ctx;
    g->timer_id = 0;
    luna_guard_fire(g, NULL);
}

/* Calls Luna with an independent loop timer guard (matches JS within()).
 * Handles synchronous hook resolution cleanly. */
static void rec_luna_call(Recommendations *rec, const char *uri, const cJSON *params,
                          int timeout_ms, void (*cb)(const cJSON *payload, void *ctx), void *ctx)
{
    LunaGuard *g = calloc(1, sizeof *g);
    if (!g) {
        if (cb) cb(NULL, ctx);
        return;
    }
    g->rec = rec;
    g->cb = cb;
    g->ctx = ctx;
    g->next = rec->luna_guards;
    rec->luna_guards = g;

    if (timeout_ms > 0) {
        g->timer_id = loop_timer_add(rec->loop, timeout_ms, 0, on_luna_guard_timeout, g);
    }
    /* Set sentinel so if luna_call_obj resolves synchronously inside the call, g is freed safely. */
    LunaCallId cid = luna_call_obj(uri, params, timeout_ms, on_luna_guard_reply, g);
    /* Check if g is still in rec->luna_guards (i.e. did NOT resolve synchronously). */
    for (LunaGuard *cur = rec->luna_guards; cur; cur = cur->next) {
        if (cur == g) {
            if (cid == 0) {
                luna_guard_fire(g, NULL);
            } else {
                g->call_id = cid;
            }
            return;
        }
    }
}

/* ------------------------------------------------------------------ rows() */

static void on_rows_luna(const cJSON *payload, void *ctx)
{
    RowsBuild *rb = ctx;
    Recommendations *rec = rb->rec;
    if (rec->rows_building == rb) rec->rows_building = NULL;

    if (rec->destroyed) {
        RowsWaiter *waiters = rb->waiters;
        free(rb);
        while (waiters) {
            RowsWaiter *next = waiters->next;
            if (waiters->cb) waiters->cb(NULL, waiters->ctx);
            free(waiters);
            waiters = next;
        }
        return;
    }

    const cJSON *all = NULL;
    if (payload && !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(payload, "returnValue"))) {
        const cJSON *ac = cJSON_GetObjectItemCaseSensitive(payload, "allContents");
        if (cJSON_IsArray(ac)) all = ac;
    }
    if (!all) log_msg("recommendations: app recommendations unavailable");

    if (rec->cached_rows_all) cJSON_Delete(rec->cached_rows_all);
    rec->cached_rows_all = all ? cJSON_Duplicate(all, 1) : cJSON_CreateArray();
    rec->cached_rows_at = clock_now_ms();

    cJSON *snapshot = cJSON_Duplicate(rec->cached_rows_all, 1);
    RowsWaiter *waiters = rb->waiters;
    free(rb);

    while (waiters) {
        RowsWaiter *next = waiters->next;
        if (!rec->destroyed && waiters->cb) waiters->cb(snapshot, waiters->ctx);
        free(waiters);
        waiters = next;
    }
    cJSON_Delete(snapshot);
}

static void fetch_rows(Recommendations *rec, int fresh,
                       void (*cb)(const cJSON *all, void *ctx), void *ctx)
{
    if (!fresh && rec->cached_rows_at &&
        clock_now_ms() - rec->cached_rows_at < REC_ROWS_MS) {
        cJSON *snap = rec->cached_rows_all
            ? cJSON_Duplicate(rec->cached_rows_all, 1) : cJSON_CreateArray();
        cb(snap, ctx);
        cJSON_Delete(snap);
        return;
    }

    RowsWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        cJSON *empty = cJSON_CreateArray();
        cb(empty, ctx);
        cJSON_Delete(empty);
        return;
    }
    w->cb = cb;
    w->ctx = ctx;

    if (rec->rows_building) {
        RowsWaiter **pp = &rec->rows_building->waiters;
        while (*pp) pp = &(*pp)->next;
        *pp = w;
        return;
    }

    RowsBuild *rb = calloc(1, sizeof *rb);
    if (!rb) {
        free(w);
        cJSON *empty = cJSON_CreateArray();
        cb(empty, ctx);
        cJSON_Delete(empty);
        return;
    }
    rb->rec = rec;
    rb->waiters = w;
    rec->rows_building = rb;

    cJSON *empty_obj = cJSON_CreateObject();
    rec_luna_call(rec, REC_CONTENTS, empty_obj, REC_METHOD_WAIT_MS, on_rows_luna, rb);
    cJSON_Delete(empty_obj);
}

/* ------------------------------------------------------------------ canOpen() */

static SupportedEntry *supported_find(Recommendations *rec, const char *app_id)
{
    for (SupportedEntry *e = rec->supported; e; e = e->next) {
        if (strcmp(e->app_id, app_id) == 0) return e;
    }
    return NULL;
}

static void supported_set(Recommendations *rec, const char *app_id, int value)
{
    SupportedEntry *e = supported_find(rec, app_id);
    if (!e) {
        e = calloc(1, sizeof *e);
        if (!e) return;
        e->app_id = strdup(app_id);
        e->next = rec->supported;
        rec->supported = e;
    }
    e->at = clock_now_ms();
    e->value = value;
}

typedef struct {
    Recommendations *rec;
    char *app_id;
    void (*cb)(int ok, void *ctx);
    void *ctx;
} CanOpenCtx;

static void on_get_app_info(const cJSON *payload, void *ctx)
{
    CanOpenCtx *co = ctx;
    if (co->rec->destroyed) {
        void (*cb)(int, void *) = co->cb;
        void *uctx = co->ctx;
        free(co->app_id);
        free(co);
        if (cb) cb(0, uctx);
        return;
    }
    int value = 0;
    if (payload) {
        const cJSON *ai = cJSON_GetObjectItemCaseSensitive(payload, "appInfo");
        const char *dp_str = cJSON_IsObject(ai)
            ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(ai, "deeplinkingParams")) : NULL;
        if (dp_str) {
            cJSON *dp = cJSON_Parse(dp_str);
            if (cJSON_IsObject(dp)) {
                const char *ct = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(dp, "contentTarget"));
                if (ct && strcmp(ct, "$CONTENTID") == 0) value = 1;
            }
            cJSON_Delete(dp);
        }
    }
    supported_set(co->rec, co->app_id, value);
    void (*cb)(int, void *) = co->cb;
    void *uctx = co->ctx;
    int destroyed = co->rec->destroyed;
    free(co->app_id);
    free(co);
    if (!destroyed && cb) cb(value, uctx);
}

static void check_can_open(Recommendations *rec, const char *app_id,
                           void (*cb)(int ok, void *ctx), void *ctx)
{
    SupportedEntry *old = supported_find(rec, app_id);
    if (old) {
        int64_t ttl = old->value ? REC_CAN_OPEN_MS : REC_ROWS_MS;
        if (clock_now_ms() - old->at < ttl) {
            cb(old->value, ctx);
            return;
        }
    }

    CanOpenCtx *co = calloc(1, sizeof *co);
    if (!co) {
        cb(0, ctx);
        return;
    }
    co->rec = rec;
    co->app_id = strdup(app_id);
    co->cb = cb;
    co->ctx = ctx;

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "id", app_id);
    rec_luna_call(rec, REC_APPMGR "/getAppInfo", params, REC_METHOD_WAIT_MS, on_get_app_info, co);
    cJSON_Delete(params);
}

/* ------------------------------------------------------------------ featured() */

struct CardJob {
    FeaturedReq *parent;
    size_t idx;
    char id[45];
    int unambiguous;
    cJSON *card;      /* owned clone of original card */
    char *query_title;
    int query_year;

    cJSON *tmdb_info; /* owned or NULL */
    int tmdb_done;
    TmdbReqId tmdb_req;
    LoopTimerId tmdb_timer;

    int af_done;
    ArtworkFallbackReqId af_req;
    LoopTimerId af_timer;
    char *af_url;

    char *picture;
    char *larger;
    int small_img;
};

struct FeaturedReq {
    Recommendations *rec;
    char *app_id;
    char *app_title;
    int details_enabled;
    RecommendationsCb cb;
    void *ctx;

    cJSON *all_rows; /* saved between rows() and canOpen() */

    CardJob *jobs;
    size_t njobs;
    size_t done_count;
    int starting;
    cJSON **results;

    struct FeaturedReq *next;
};

static void featured_req_unlink(Recommendations *rec, FeaturedReq *fr)
{
    FeaturedReq **pp = &rec->featured_reqs;
    while (*pp) {
        if (*pp == fr) {
            *pp = fr->next;
            fr->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void cancel_card_timers_and_reqs(Recommendations *rec, CardJob *cj)
{
    if (cj->tmdb_timer) {
        loop_timer_cancel(rec->loop, cj->tmdb_timer);
        cj->tmdb_timer = 0;
    }
    if (cj->tmdb_req) {
        if (rec->tmdb_cancel) rec->tmdb_cancel(cj->tmdb_req, rec->hook_ctx);
        else if (rec->tmdb) tmdb_cancel(rec->tmdb, cj->tmdb_req);
        cj->tmdb_req = 0;
    }
    if (cj->af_timer) {
        loop_timer_cancel(rec->loop, cj->af_timer);
        cj->af_timer = 0;
    }
    if (cj->af_req) {
        if (rec->artwork_cancel) rec->artwork_cancel(cj->af_req, rec->hook_ctx);
        else if (rec->artwork_fallback) artwork_fallback_cancel(rec->artwork_fallback, cj->af_req);
        cj->af_req = 0;
    }
}

static void featured_req_free(FeaturedReq *fr)
{
    if (!fr) return;
    Recommendations *rec = fr->rec;
    featured_req_unlink(rec, fr);
    if (fr->all_rows) cJSON_Delete(fr->all_rows);
    if (fr->jobs) {
        for (size_t i = 0; i < fr->njobs; i++) {
            cancel_card_timers_and_reqs(rec, &fr->jobs[i]);
            cJSON_Delete(fr->jobs[i].card);
            free(fr->jobs[i].query_title);
            if (fr->jobs[i].tmdb_info) cJSON_Delete(fr->jobs[i].tmdb_info);
            free(fr->jobs[i].af_url);
            free(fr->jobs[i].picture);
            free(fr->jobs[i].larger);
        }
        free(fr->jobs);
    }
    if (fr->results) {
        for (size_t i = 0; i < fr->njobs; i++) {
            if (fr->results[i]) cJSON_Delete(fr->results[i]);
        }
        free(fr->results);
    }
    free(fr->app_id);
    free(fr->app_title);
    free(fr);
}

static void featured_req_deliver(FeaturedReq *fr, cJSON *res)
{
    Recommendations *rec = fr->rec;
    RecommendationsCb cb = fr->cb;
    void *ctx = fr->ctx;
    featured_req_free(fr);
    if (!rec->destroyed && cb) cb(res, ctx);
    else if (res) cJSON_Delete(res);
}

static void overlay_json_fields(cJSON *dst, const cJSON *src)
{
    if (!cJSON_IsObject(dst) || !cJSON_IsObject(src)) return;
    for (const cJSON *it = src->child; it; it = it->next) {
        if (!it->string) continue;
        cJSON_DeleteItemFromObjectCaseSensitive(dst, it->string);
        cJSON_AddItemToObject(dst, it->string, cJSON_Duplicate(it, 1));
    }
}

static void featured_req_complete(FeaturedReq *fr)
{
    cJSON *arr = cJSON_CreateArray();
    for (size_t i = 0; i < fr->njobs; i++) {
        cJSON_AddItemToArray(arr, fr->results[i]);
        fr->results[i] = NULL;
    }
    cJSON *shelf = cJSON_CreateObject();
    cJSON_AddStringToObject(shelf, "kind", "recommendations");
    cJSON_AddStringToObject(shelf, "provider", "");
    cJSON_AddItemToObject(shelf, "items", arr);
    featured_req_deliver(fr, shelf);
}

static void finalize_card(CardJob *cj)
{
    FeaturedReq *fr = cj->parent;
    const char *tmdb_art = cj->tmdb_info
        ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cj->tmdb_info, "background"))
        : NULL;
    if (tmdb_art && !tmdb_art[0]) tmdb_art = NULL;

    const char *picture = cj->picture ? cj->picture : "";
    const char *larger = (cj->larger && cj->larger[0]) ? cj->larger : NULL;
    const char *fb_art = (cj->af_url && cj->af_url[0]) ? cj->af_url : NULL;
    const char *best = tmdb_art ? tmdb_art : (larger ? larger : fb_art);

    char out_id[45];
    if (cj->unambiguous) {
        snprintf(out_id, sizeof out_id, "%s", cj->id);
    } else {
        snprintf(out_id, sizeof out_id, "app:%s", cj->id + 4);
    }

    const char *name = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cj->card, "titleText"));
    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "id", out_id);
    cJSON_AddStringToObject(item, "name", name ? name : "");
    cJSON_AddStringToObject(item, "type", "");
    cJSON_AddStringToObject(item, "genre", "");
    cJSON_AddNumberToObject(item, "year", 0);
    cJSON_AddNumberToObject(item, "rating", 0);
    cJSON_AddStringToObject(item, "overview", "");
    cJSON_AddStringToObject(item, "background", picture);
    cJSON_AddStringToObject(item, "logo", "");

    if (cj->tmdb_info) overlay_json_fields(item, cj->tmdb_info);

    cJSON_DeleteItemFromObjectCaseSensitive(item, "background");
    cJSON_AddStringToObject(item, "background", best ? best : picture);
    if (!tmdb_art && best) {
        cJSON_DeleteItemFromObjectCaseSensitive(item, "backgroundFallback");
        cJSON_AddStringToObject(item, "backgroundFallback", picture);
    }

    fr->results[cj->idx] = item;
    fr->done_count++;
    if (!fr->starting && fr->done_count == fr->njobs) {
        featured_req_complete(fr);
    }
}

static void on_card_af_done(const char *url, void *ctx)
{
    CardJob *cj = ctx;
    if (cj->af_done) return;
    cj->af_done = 1;
    cj->af_req = 0;
    if (cj->af_timer) {
        loop_timer_cancel(cj->parent->rec->loop, cj->af_timer);
        cj->af_timer = 0;
    }
    cj->af_url = strdup(url ? url : "");
    finalize_card(cj);
}

static void on_card_af_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    CardJob *cj = ctx;
    cj->af_timer = 0;
    if (cj->af_done) return;
    Recommendations *rec = cj->parent->rec;
    if (cj->af_req) {
        if (rec->artwork_cancel) rec->artwork_cancel(cj->af_req, rec->hook_ctx);
        else if (rec->artwork_fallback) artwork_fallback_cancel(rec->artwork_fallback, cj->af_req);
        cj->af_req = 0;
    }
    on_card_af_done("", cj);
}

static void after_card_tmdb(CardJob *cj)
{
    FeaturedReq *fr = cj->parent;
    Recommendations *rec = fr->rec;

    CardImage ci = card_image_info(cj->card);
    cj->picture = ci.url;
    cj->small_img = ci.small;

    const char *tmdb_art = cj->tmdb_info
        ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cj->tmdb_info, "background"))
        : NULL;
    int has_tmdb_art = tmdb_art && tmdb_art[0];

    if (!has_tmdb_art) {
        char *thumb = image_url(cJSON_GetObjectItemCaseSensitive(cj->card, "image"));
        cj->larger = larger_backdrop(fr->app_id, cj->picture, thumb);
        free(thumb);
    } else {
        cj->larger = strdup("");
    }

    int has_larger = cj->larger && cj->larger[0];
    int has_af = rec->artwork_lookup != NULL || rec->artwork_fallback != NULL;

    if (!has_tmdb_art && !has_larger && fr->details_enabled && cj->small_img && has_af) {
        cj->af_timer = loop_timer_add(rec->loop, REC_DETAIL_WAIT_MS, 0, on_card_af_timeout, cj);
        ArtworkFallbackReqId rid = rec->artwork_lookup
            ? rec->artwork_lookup(cj->query_title, fr->app_title, cj->query_year,
                                  on_card_af_done, cj, rec->hook_ctx)
            : artwork_fallback_find(rec->artwork_fallback, cj->query_title, fr->app_title,
                                    cj->query_year, on_card_af_done, cj);
        if (!cj->af_done) cj->af_req = rid;
        return;
    }

    finalize_card(cj);
}

static void on_card_tmdb_done(cJSON *info, void *ctx)
{
    CardJob *cj = ctx;
    if (cj->tmdb_done) {
        if (info) cJSON_Delete(info);
        return;
    }
    cj->tmdb_done = 1;
    cj->tmdb_req = 0;
    if (cj->tmdb_timer) {
        loop_timer_cancel(cj->parent->rec->loop, cj->tmdb_timer);
        cj->tmdb_timer = 0;
    }
    cj->tmdb_info = info;
    after_card_tmdb(cj);
}

static void on_card_tmdb_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    CardJob *cj = ctx;
    cj->tmdb_timer = 0;
    if (cj->tmdb_done) return;
    Recommendations *rec = cj->parent->rec;
    if (cj->tmdb_req) {
        if (rec->tmdb_cancel) rec->tmdb_cancel(cj->tmdb_req, rec->hook_ctx);
        else if (rec->tmdb) tmdb_cancel(rec->tmdb, cj->tmdb_req);
        cj->tmdb_req = 0;
    }
    on_card_tmdb_done(NULL, cj);
}

typedef struct {
    char id[45];
    char **cids;
    size_t ncids;
} LinkSet;

static LinkSet *find_link_set(LinkSet *sets, size_t nsets, const char *id)
{
    for (size_t i = 0; i < nsets; i++) {
        if (strcmp(sets[i].id, id) == 0) return &sets[i];
    }
    return NULL;
}

static void link_set_add(LinkSet *s, const char *cid)
{
    for (size_t i = 0; i < s->ncids; i++) {
        if (strcmp(s->cids[i], cid) == 0) return;
    }
    char **nc = realloc(s->cids, (s->ncids + 1) * sizeof *nc);
    if (!nc) return;
    s->cids = nc;
    s->cids[s->ncids++] = strdup(cid);
}

static void on_featured_can_open(int ok, void *ctx)
{
    FeaturedReq *fr = ctx;
    Recommendations *rec = fr->rec;
    if (!ok) {
        featured_req_deliver(fr, NULL);
        return;
    }

    size_t nlist = 0;
    const cJSON **list = filter_cards(fr->all_rows, fr->app_id, &nlist);
    if (nlist == 0) {
        free(list);
        featured_req_deliver(fr, NULL);
        return;
    }

    /* Deduplicate by itemId across ALL cards in list, tracking distinct contentIds per itemId. */
    LinkSet *links = calloc(nlist, sizeof *links);
    size_t nlinks = 0;
    const cJSON *picked[REC_MAX_ITEMS];
    char picked_ids[REC_MAX_ITEMS][45];
    size_t npicked = 0;

    for (size_t i = 0; i < nlist; i++) {
        const char *tt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(list[i], "titleText"));
        const cJSON *oc = cJSON_GetObjectItemCaseSensitive(list[i], "onClick");
        const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(oc, "contentId"));
        char id[45];
        item_id_for(fr->app_id, tt, id);
        LinkSet *ls = find_link_set(links, nlinks, id);
        if (ls) {
            link_set_add(ls, cid);
        } else {
            snprintf(links[nlinks].id, sizeof links[nlinks].id, "%s", id);
            link_set_add(&links[nlinks], cid);
            nlinks++;
            if (npicked < REC_MAX_ITEMS) {
                picked[npicked] = list[i];
                snprintf(picked_ids[npicked], sizeof picked_ids[npicked], "%s", id);
                npicked++;
            }
        }
    }
    free(list);

    fr->njobs = npicked;
    fr->jobs = calloc(npicked, sizeof *fr->jobs);
    fr->results = calloc(npicked, sizeof *fr->results);

    for (size_t i = 0; i < npicked; i++) {
        CardJob *cj = &fr->jobs[i];
        cj->parent = fr;
        cj->idx = i;
        snprintf(cj->id, sizeof cj->id, "%s", picked_ids[i]);
        LinkSet *ls = find_link_set(links, nlinks, cj->id);
        cj->unambiguous = (ls && ls->ncids == 1);
        cj->card = cJSON_Duplicate(picked[i], 1);
        lookup_title(cj->card, &cj->query_title, &cj->query_year);
    }

    for (size_t i = 0; i < nlinks; i++) {
        for (size_t j = 0; j < links[i].ncids; j++) free(links[i].cids[j]);
        free(links[i].cids);
    }
    free(links);

    cJSON_Delete(fr->all_rows);
    fr->all_rows = NULL;

    /* Start enrichment for each card. fr->starting defers freeing fr until loop finishes. */
    int has_tmdb = rec->tmdb_lookup != NULL || rec->tmdb != NULL;
    fr->starting = 1;
    for (size_t i = 0; i < npicked; i++) {
        CardJob *cj = &fr->jobs[i];
        if (fr->details_enabled && has_tmdb) {
            cj->tmdb_timer = loop_timer_add(rec->loop, REC_DETAIL_WAIT_MS, 0, on_card_tmdb_timeout, cj);
            TmdbReqId rid = rec->tmdb_lookup
                ? rec->tmdb_lookup(cj->query_title, fr->app_title, cj->query_year,
                                   on_card_tmdb_done, cj, rec->hook_ctx)
                : tmdb_details_by_title(rec->tmdb, cj->query_title, fr->app_title,
                                        cj->query_year, on_card_tmdb_done, cj);
            if (!cj->tmdb_done) cj->tmdb_req = rid;
        } else {
            cj->tmdb_done = 1;
            after_card_tmdb(cj);
        }
    }
    fr->starting = 0;
    if (fr->done_count == fr->njobs) {
        featured_req_complete(fr);
    }
}

static void on_featured_rows(const cJSON *all, void *ctx)
{
    FeaturedReq *fr = ctx;
    size_t nlist = 0;
    const cJSON **list = filter_cards(all, fr->app_id, &nlist);
    free(list);
    if (nlist == 0) {
        featured_req_deliver(fr, NULL);
        return;
    }
    fr->all_rows = cJSON_Duplicate(all, 1);
    check_can_open(fr->rec, fr->app_id, on_featured_can_open, fr);
}

void recommendations_featured(Recommendations *rec, const char *app_id,
                              const char *app_title, int details_enabled,
                              RecommendationsCb cb, void *ctx)
{
    if (!rec || rec->destroyed || !cb) return;
    if (!app_id || !app_id[0]) {
        cb(NULL, ctx);
        return;
    }

    FeaturedReq *fr = calloc(1, sizeof *fr);
    if (!fr) {
        cb(NULL, ctx);
        return;
    }
    fr->rec = rec;
    fr->app_id = strdup(app_id);
    fr->app_title = strdup(app_title ? app_title : "");
    fr->details_enabled = details_enabled ? 1 : 0;
    fr->cb = cb;
    fr->ctx = ctx;
    fr->next = rec->featured_reqs;
    rec->featured_reqs = fr;

    fetch_rows(rec, 0, on_featured_rows, fr);
}

/* ------------------------------------------------------------------ open() & launch() */

typedef struct {
    Recommendations *rec;
    char *app_id;
    char *content_id;
    RecommendationsCb cb;
    void *ctx;
} OpenReq;

static void on_open_luna(const cJSON *payload, void *ctx)
{
    OpenReq *o = ctx;
    Recommendations *rec = o->rec;
    RecommendationsCb cb = o->cb;
    void *uctx = o->ctx;
    free(o->app_id);
    free(o->content_id);
    free(o);
    if (!rec->destroyed && cb) {
        cb(payload ? cJSON_Duplicate(payload, 1) : NULL, uctx);
    }
}

static void on_open_can_open(int ok, void *ctx)
{
    OpenReq *o = ctx;
    Recommendations *rec = o->rec;
    if (!ok) {
        RecommendationsCb cb = o->cb;
        void *uctx = o->ctx;
        free(o->app_id);
        free(o->content_id);
        free(o);
        if (!rec->destroyed && cb) cb(NULL, uctx);
        return;
    }

    cJSON *params = cJSON_CreateObject();
    cJSON_AddStringToObject(params, "id", o->app_id);
    cJSON *rp = cJSON_CreateObject();
    cJSON *dp = cJSON_CreateObject();
    cJSON_AddStringToObject(dp, "target", "$CONTENTID");
    cJSON_AddStringToObject(dp, "value", o->content_id);
    cJSON_AddItemToObject(rp, "deeplinkingParams", dp);
    cJSON_AddItemToObject(params, "replaceParams", rp);

    rec_luna_call(rec, REC_APPMGR "/launch", params, 0, on_open_luna, o);
    cJSON_Delete(params);
}

void recommendations_open(Recommendations *rec, const char *app_id,
                          const char *content_id, RecommendationsCb cb, void *ctx)
{
    if (!rec || rec->destroyed || !cb) return;
    if (!app_id || !app_id[0] || !content_id) {
        cb(NULL, ctx);
        return;
    }
    OpenReq *o = calloc(1, sizeof *o);
    if (!o) {
        cb(NULL, ctx);
        return;
    }
    o->rec = rec;
    o->app_id = strdup(app_id);
    o->content_id = strdup(content_id);
    o->cb = cb;
    o->ctx = ctx;
    check_can_open(rec, app_id, on_open_can_open, o);
}

typedef struct {
    Recommendations *rec;
    char *app_id;
    char rec_id[45];
    RecommendationsCb cb;
    void *ctx;
} LaunchReq;

static void on_launch_rows(const cJSON *all, void *ctx)
{
    LaunchReq *lr = ctx;
    Recommendations *rec = lr->rec;

    size_t nlist = 0;
    const cJSON **list = filter_cards(all, lr->app_id, &nlist);
    const char *matched_cid = NULL;
    int ambiguous = 0;

    for (size_t i = 0; i < nlist; i++) {
        const char *tt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(list[i], "titleText"));
        char id[45];
        item_id_for(lr->app_id, tt, id);
        if (strcmp(id, lr->rec_id) != 0) continue;
        const cJSON *oc = cJSON_GetObjectItemCaseSensitive(list[i], "onClick");
        const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(oc, "contentId"));
        if (!matched_cid) {
            matched_cid = cid;
        } else if (strcmp(matched_cid, cid) != 0) {
            ambiguous = 1;
            break;
        }
    }
    char *cid_copy = (matched_cid && !ambiguous) ? strdup(matched_cid) : NULL;
    free(list);

    char *app_id = lr->app_id;
    RecommendationsCb cb = lr->cb;
    void *uctx = lr->ctx;
    free(lr);

    if (!cid_copy) {
        free(app_id);
        if (!rec->destroyed && cb) cb(NULL, uctx);
        return;
    }
    recommendations_open(rec, app_id, cid_copy, cb, uctx);
    free(app_id);
    free(cid_copy);
}

static void on_launch_can_open(int ok, void *ctx)
{
    LaunchReq *lr = ctx;
    if (!ok) {
        Recommendations *rec = lr->rec;
        RecommendationsCb cb = lr->cb;
        void *uctx = lr->ctx;
        free(lr->app_id);
        free(lr);
        if (!rec->destroyed && cb) cb(NULL, uctx);
        return;
    }
    fetch_rows(lr->rec, 1, on_launch_rows, lr);
}

void recommendations_launch(Recommendations *rec, const char *app_id,
                            const char *rec_id, RecommendationsCb cb, void *ctx)
{
    if (!rec || rec->destroyed || !cb) return;
    if (!app_id || !app_id[0] || !is_valid_rec_id(rec_id)) {
        cb(NULL, ctx);
        return;
    }
    LaunchReq *lr = calloc(1, sizeof *lr);
    if (!lr) {
        cb(NULL, ctx);
        return;
    }
    lr->rec = rec;
    lr->app_id = strdup(app_id);
    snprintf(lr->rec_id, sizeof lr->rec_id, "%s", rec_id);
    lr->cb = cb;
    lr->ctx = ctx;
    check_can_open(rec, app_id, on_launch_can_open, lr);
}

/* ------------------------------------------------------------------ lifecycle */

Recommendations *recommendations_new(const RecommendationsOpts *opts)
{
    if (!opts || !opts->loop) return NULL;
    Recommendations *rec = calloc(1, sizeof *rec);
    if (!rec) return NULL;
    rec->loop = opts->loop;
    rec->tmdb = opts->tmdb;
    rec->artwork_fallback = opts->artwork_fallback;
    rec->tmdb_lookup = opts->tmdb_lookup;
    rec->tmdb_cancel = opts->tmdb_cancel;
    rec->artwork_lookup = opts->artwork_lookup;
    rec->artwork_cancel = opts->artwork_cancel;
    rec->hook_ctx = opts->hook_ctx;
    return rec;
}

void recommendations_free(Recommendations *rec)
{
    if (!rec || rec->destroyed) return;
    rec->destroyed = 1;

    while (rec->luna_guards) {
        LunaGuard *g = rec->luna_guards;
        luna_guard_fire(g, NULL);
    }

    while (rec->featured_reqs) {
        featured_req_free(rec->featured_reqs);
    }

    SupportedEntry *e = rec->supported;
    while (e) {
        SupportedEntry *next = e->next;
        free(e->app_id);
        free(e);
        e = next;
    }
    if (rec->cached_rows_all) cJSON_Delete(rec->cached_rows_all);
    free(rec);
}

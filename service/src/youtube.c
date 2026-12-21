/* YouTube: new videos from the channels you subscribe to, in YouTube's Top Shelf.
 * 100% behavioral parity with service/youtube.js. */
#include "youtube.h"

#include <ctype.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_client.h"
#include "util.h"

#define YT_APP           "youtube.leanback.v4"
#define YT_SCOPE         "https://www.googleapis.com/auth/youtube.readonly"
#define YT_MAX_CHANNELS  200
#define YT_PER_CHANNEL   3
#define YT_MAX_ITEMS     15
#define YT_PARALLEL      6
#define YT_DAY_MS        (24LL * 3600LL * 1000LL)
#define YT_SUBS_MS       (6LL * 3600LL * 1000LL)
#define YT_FEED_MIN_MS   (30LL * 60LL * 1000LL)
#define YT_RETRY_MS      (10LL * 60LL * 1000LL)
#define YT_DAILY_UNITS   7000LL
#define YT_SHORT_S       60
#define YT_MAYBE_SHORT_S 180
#define YT_FIRST_WAIT_MS 5000
#define YT_WARM_MS       (30 * 1000)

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

static int is_word_or_dash(char c)
{
    return isalnum((unsigned char)c) || c == '_' || c == '-';
}

static int is_valid_client_id(const char *id)
{
    const char *suf = ".apps.googleusercontent.com";
    size_t sl = strlen(suf), il = id ? strlen(id) : 0;
    if (il <= sl || strcmp(id + il - sl, suf) != 0) return 0;
    for (size_t i = 0; i < il - sl; i++) {
        char c = id[i];
        if (!isalnum((unsigned char)c) && c != '_' && c != '.' && c != '-') return 0;
    }
    return 1;
}

static int is_valid_channel_id(const char *c)
{
    if (!c || strlen(c) != 24 || c[0] != 'U' || c[1] != 'C') return 0;
    for (int i = 2; i < 24; i++) {
        if (!is_word_or_dash(c[i])) return 0;
    }
    return 1;
}

static int is_valid_video_id(const char *v)
{
    if (!v || strlen(v) != 11) return 0;
    for (int i = 0; i < 11; i++) {
        if (!is_word_or_dash(v[i])) return 0;
    }
    return 1;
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

/* Howard Hinnant days-from-civil (1970-01-01 = 0), 64-bit safe on 32-bit ARM. */
static int64_t days_from_civil(int64_t y, unsigned m, unsigned d)
{
    y -= (m <= 2);
    int64_t era = (y >= 0 ? y : y - 399) / 400;
    unsigned yoe = (unsigned)(y - era * 400);
    unsigned doy = (153 * (m + (m > 2 ? -3 : 9)) + 2) / 5 + d - 1;
    unsigned doe = yoe * 365 + yoe / 4 - yoe / 100 + doy;
    return era * 146097 + (int64_t)doe - 719468;
}

/* Parses ISO-8601 UTC/offset timestamp into epoch ms, or 0 on invalid. */
static int64_t parse_iso8601_ms(const char *s)
{
    if (!s) return 0;
    int yr = 0, mo = 0, dy = 0, hr = 0, mn = 0, sc = 0;
    int pos = 0;
    if (sscanf(s, "%4d-%2d-%2dT%2d:%2d:%2d%n", &yr, &mo, &dy, &hr, &mn, &sc, &pos) < 6) {
        return 0;
    }
    if (mo < 1 || mo > 12 || dy < 1 || dy > 31 || hr < 0 || hr > 23 || mn < 0 || mn > 59 || sc < 0 || sc > 60) {
        return 0;
    }
    const char *p = s + pos;
    int ms = 0;
    if (*p == '.') {
        p++;
        int mult = 100;
        while (isdigit((unsigned char)*p)) {
            if (mult > 0) { ms += (*p - '0') * mult; mult /= 10; }
            p++;
        }
    }
    int tz_offset_sec = 0;
    if (*p == 'Z' || *p == 'z') {
        p++;
    } else if (*p == '+' || *p == '-') {
        int sign = (*p == '+') ? 1 : -1;
        p++;
        int tzh = 0, tzm = 0, tpos = 0;
        if (sscanf(p, "%2d:%2d%n", &tzh, &tzm, &tpos) == 2 ||
            sscanf(p, "%2d%2d%n", &tzh, &tzm, &tpos) == 2) {
            tz_offset_sec = sign * (tzh * 3600 + tzm * 60);
            p += tpos;
        } else {
            return 0;
        }
    }
    if (*p != '\0') return 0;
    int64_t days = days_from_civil(yr, (unsigned)mo, (unsigned)dy);
    int64_t sec = days * 86400LL + (int64_t)hr * 3600LL + (int64_t)mn * 60LL + (int64_t)sc - tz_offset_sec;
    return sec * 1000LL + ms;
}

/* "PT1H2M3S" in seconds; live and upcoming videos have "P0D". */
int yt_duration(const char *iso)
{
    if (!iso || iso[0] != 'P') return 0;
    const char *p = iso + 1;
    int64_t days = 0, hours = 0, mins = 0, secs = 0;

    if (isdigit((unsigned char)*p)) {
        const char *q = p;
        int64_t v = 0;
        while (isdigit((unsigned char)*q)) { v = v * 10 + (*q - '0'); q++; }
        if (*q != 'D') return 0;
        days = v;
        p = q + 1;
    }
    if (*p == 'T') {
        p++;
        if (isdigit((unsigned char)*p)) {
            const char *q = p;
            int64_t v = 0;
            while (isdigit((unsigned char)*q)) { v = v * 10 + (*q - '0'); q++; }
            if (*q == 'H') { hours = v; p = q + 1; }
        }
        if (isdigit((unsigned char)*p)) {
            const char *q = p;
            int64_t v = 0;
            while (isdigit((unsigned char)*q)) { v = v * 10 + (*q - '0'); q++; }
            if (*q == 'M') { mins = v; p = q + 1; }
        }
        if (isdigit((unsigned char)*p)) {
            const char *q = p;
            int64_t v = 0;
            while (isdigit((unsigned char)*q)) { v = v * 10 + (*q - '0'); q++; }
            if (*q == 'S') { secs = v; p = q + 1; }
        }
    }
    if (*p != '\0') return 0;
    int64_t total = ((days * 24 + hours) * 60 + mins) * 60 + secs;
    return total > 0 ? (int)total : 0;
}

static size_t utf8_char_len(const unsigned char *p, size_t rem)
{
    if (rem == 0) return 0;
    unsigned char c = p[0];
    size_t n = 1;
    if (c < 0x80) n = 1;
    else if ((c & 0xE0) == 0xC0) n = 2;
    else if ((c & 0xF0) == 0xE0) n = 3;
    else if ((c & 0xF8) == 0xF0) n = 4;
    return n <= rem ? n : rem;
}

/* At most max_bytes of UTF-8, cut between characters, ending with UTF-8 ellipsis "…" (3 bytes). */
char *yt_fit(const char *text, size_t max_bytes)
{
    char *s = strdup_trimmed(text);
    if (!s) return strdup("");
    size_t len = strlen(s);
    if (len <= max_bytes) return s;

    const char *ell = "\xE2\x80\xA6"; /* U+2026 */
    size_t ell_len = 3;
    if (max_bytes < ell_len) {
        free(s);
        return strdup(ell);
    }

    size_t used = ell_len;
    size_t pos = 0;
    while (pos < len) {
        size_t cl = utf8_char_len((const unsigned char *)s + pos, len - pos);
        if (used + cl > max_bytes) break;
        used += cl;
        pos += cl;
    }
    while (pos > 0 && is_ascii_ws((unsigned char)s[pos - 1])) pos--;

    char *out = malloc(pos + ell_len + 1);
    if (!out) {
        free(s);
        return strdup("");
    }
    memcpy(out, s, pos);
    memcpy(out + pos, ell, ell_len);
    out[pos + ell_len] = '\0';
    free(s);
    return out;
}

static int contains_ci(const char *hay, const char *needle)
{
    size_t nl = strlen(needle);
    for (const char *p = hay; *p; p++) {
        size_t i = 0;
        while (i < nl && p[i] && tolower((unsigned char)p[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == nl) return 1;
    }
    return 0;
}

static int is_hashtag_line(const char *line)
{
    const char *p = line;
    int words = 0;
    while (*p) {
        while (*p && is_ascii_ws((unsigned char)*p)) p++;
        if (!*p) break;
        if (p[0] != '#' || !p[1] || is_ascii_ws((unsigned char)p[1])) return 0;
        words++;
        while (*p && !is_ascii_ws((unsigned char)*p)) p++;
    }
    return words > 0;
}

static int is_chapter_line(const char *line)
{
    const char *p = line;
    if (*p == '(') p++;
    if (!isdigit((unsigned char)*p)) return 0;
    p++;
    if (isdigit((unsigned char)*p)) p++;
    if (*p != ':') return 0;
    p++;
    return isdigit((unsigned char)p[0]) && isdigit((unsigned char)p[1]);
}

/* UTF-16 code unit length of a UTF-8 string (matching JS String.length). */
static size_t utf16_len(const char *s)
{
    size_t units = 0;
    size_t len = strlen(s);
    size_t pos = 0;
    while (pos < len) {
        size_t cl = utf8_char_len((const unsigned char *)s + pos, len - pos);
        units += (cl == 4) ? 2 : 1;
        pos += cl;
    }
    return units;
}

char *yt_blurb(const char *description)
{
    if (!description || !description[0]) return strdup("");
    StrBuf out;
    sb_init(&out);
    size_t out_u16 = 0;

    const char *p = description;
    while (*p) {
        const char *nl = strchr(p, '\n');
        size_t raw_len = nl ? (size_t)(nl - p) : strlen(p);
        const char *s = p;
        size_t len = raw_len;
        while (len > 0 && is_ascii_ws((unsigned char)*s)) { s++; len--; }
        while (len > 0 && is_ascii_ws((unsigned char)s[len - 1])) len--;

        if (len > 0) {
            char *line = malloc(len + 1);
            if (line) {
                memcpy(line, s, len);
                line[len] = '\0';
                int drop = contains_ci(line, "http://") || contains_ci(line, "https://") ||
                           contains_ci(line, "www.") || is_hashtag_line(line) ||
                           is_chapter_line(line);
                if (!drop) {
                    size_t lu16 = utf16_len(line);
                    if (out.len > 0 && out_u16 + lu16 > 300) {
                        free(line);
                        break;
                    }
                    if (out.len > 0) {
                        sb_putc(&out, ' ');
                        out_u16 += 1;
                    }
                    sb_append(&out, line, len);
                    out_u16 += lu16;
                }
                free(line);
            }
        }
        if (!nl) break;
        p = nl + 1;
    }

    char *fitted = yt_fit(out.data ? out.data : "", 400);
    sb_free(&out);
    return fitted;
}

char *yt_play_time(int seconds)
{
    int m = (int)floor((double)seconds / 60.0 + 0.5);
    if (m < 1) m = 1;
    if (m < 60) return lang_fmt_dup(tr("%d min"), m);
    if (m % 60 != 0) return lang_fmt_dup(tr("%d hr %d min"), m / 60, m % 60);
    return lang_fmt_dup(tr("%d hr"), m / 60);
}

static const char *const YT_AGO[6][2] = {
    { tn("%d minute ago"), tn("%d minutes ago") },
    { tn("%d hour ago"),   tn("%d hours ago") },
    { tn("%d day ago"),    tn("%d days ago") },
    { tn("%d week ago"),   tn("%d weeks ago") },
    { tn("%d month ago"),  tn("%d months ago") },
    { tn("%d year ago"),   tn("%d years ago") }
};

char *yt_age(int64_t ms)
{
    int64_t clamped = ms < 0 ? 0 : ms;
    int64_t min = clamped / 60000LL;
    int64_t h = min / 60;
    int64_t d = h / 24;
    if (min < 1) return strdup(tr("Just now"));
    if (min < 60) return lang_fmt_dup(tr(YT_AGO[0][min == 1 ? 0 : 1]), (int)min);
    if (h < 24) return lang_fmt_dup(tr(YT_AGO[1][h == 1 ? 0 : 1]), (int)h);
    if (d < 7) return lang_fmt_dup(tr(YT_AGO[2][d == 1 ? 0 : 1]), (int)d);
    if (d < 31) {
        int w = (int)(d / 7);
        return lang_fmt_dup(tr(YT_AGO[3][w == 1 ? 0 : 1]), w);
    }
    if (d < 365) {
        int mo = (int)(d / 30);
        return lang_fmt_dup(tr(YT_AGO[4][mo == 1 ? 0 : 1]), mo);
    }
    int y = (int)(d / 365);
    return lang_fmt_dup(tr(YT_AGO[5][y == 1 ? 0 : 1]), y);
}

int yt_content_id(const char *app_id, const char *id, char *out, size_t cap)
{
    if (!app_id || strcmp(app_id, YT_APP) != 0) return 0;
    if (!id || strncmp(id, "yt:", 3) != 0 || !is_valid_video_id(id + 3)) return 0;
    if (out && cap > 0) {
        int n = snprintf(out, cap, "v=%s", id + 3);
        if (n < 0 || (size_t)n >= cap) return 0;
    }
    return 1;
}

static const char *best_https_thumbnail(const cJSON *thumbnails)
{
    if (!cJSON_IsObject(thumbnails)) return "";
    static const char *const KEYS[] = { "maxres", "standard", "high", "medium", "default" };
    for (size_t i = 0; i < sizeof KEYS / sizeof KEYS[0]; i++) {
        const cJSON *p = cJSON_GetObjectItemCaseSensitive(thumbnails, KEYS[i]);
        const char *u = cJSON_IsObject(p)
            ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(p, "url")) : NULL;
        if (u && strncmp(u, "https://", 8) == 0) return u;
    }
    return "";
}

/* ------------------------------------------------------------------ form / query helpers */

typedef struct {
    const char *k;
    const char *v;
} KV;

static char *encode_form(const KV *pairs, size_t n)
{
    StrBuf sb;
    sb_init(&sb);
    for (size_t i = 0; i < n; i++) {
        if (!pairs[i].k || !pairs[i].v) continue;
        char *ek = url_encode(pairs[i].k);
        char *ev = url_encode(pairs[i].v);
        if (sb.len > 0) sb_putc(&sb, '&');
        sb_printf(&sb, "%s=%s", ek ? ek : "", ev ? ev : "");
        free(ek);
        free(ev);
    }
    return sb_take(&sb);
}

/* ------------------------------------------------------------------ YouTube struct & state */

typedef struct {
    char code[64];
    char url[256];
    char device[512];
    int64_t expires_at;
    double interval_s;
    char *client_id;
    char *secret;
} PendingAuth;

typedef struct {
    char id[16];
    char *title;
    char *channel;
    char *description;
    int seconds;
    int64_t at;
    char *picture;
} YtVideo;

typedef struct ActiveWork {
    WorkId wid;
    struct ActiveWork *next;
} ActiveWork;

typedef struct RenewWaiter {
    void (*cb)(const char *token, int status, const char *err, void *ctx);
    void *ctx;
    struct RenewWaiter *next;
} RenewWaiter;

typedef struct RefreshWaiter {
    void (*cb)(int ok, void *ctx);
    void *ctx;
    int cancelled;
    struct RefreshWaiter *next;
} RefreshWaiter;

typedef struct FeaturedWait {
    YouTube *yt;
    YouTubeJsonCb cb;
    void *ctx;
    LoopTimerId timer;
    RefreshWaiter *rw;
    int settled;
    struct FeaturedWait *next;
} FeaturedWait;

typedef struct FeedJob FeedJob;

struct YouTube {
    Loop *loop;
    WorkPool *work;
    cJSON *(*read_config)(void *cb_ctx);
    int (*write_config)(const cJSON *cfg, void *cb_ctx);
    void (*emit)(const char *event, void *cb_ctx);
    void (*log_cb)(const char *line, void *cb_ctx);
    void *cb_ctx;

    char oauth_base[512];
    char api_base[512];

    PendingAuth *pending;
    LoopTimerId poll_timer;
    LoopTimerId warm_timer;
    char error[512];

    int renewing;
    RenewWaiter *renew_waiters;

    uint64_t sign_in;

    int64_t subs_at;
    char **subs_ids;
    size_t subs_count;

    int64_t feed_at;
    int feed_valid;
    YtVideo *feed_videos;
    size_t feed_count;
    int feed_cost;

    FeedJob *fetching;
    RefreshWaiter *refresh_waiters;
    int64_t failed_at;

    FeaturedWait *featured_waits;
    ActiveWork *active_works;

    int refs;
    int destroyed;
};

static void yt_log(YouTube *yt, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void yt_log(YouTube *yt, const char *fmt, ...)
{
    char buf[1024];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(buf, sizeof buf, fmt, ap);
    va_end(ap);
    if (yt && yt->log_cb) yt->log_cb(buf, yt->cb_ctx);
    else log_msg("%s", buf);
}

static void yt_emit(YouTube *yt, const char *ev)
{
    if (yt && !yt->destroyed && yt->emit) yt->emit(ev, yt->cb_ctx);
}

static cJSON *yt_read_cfg(YouTube *yt)
{
    cJSON *cfg = yt->read_config ? yt->read_config(yt->cb_ctx) : config_read();
    return cfg ? cfg : cJSON_CreateObject();
}

static int yt_write_cfg(YouTube *yt, const cJSON *cfg)
{
    return yt->write_config ? yt->write_config(cfg, yt->cb_ctx) : config_write(cfg);
}

static void pending_free(PendingAuth *p)
{
    if (!p) return;
    free(p->client_id);
    free(p->secret);
    free(p);
}

static void subs_clear(YouTube *yt)
{
    for (size_t i = 0; i < yt->subs_count; i++) free(yt->subs_ids[i]);
    free(yt->subs_ids);
    yt->subs_ids = NULL;
    yt->subs_count = 0;
    yt->subs_at = 0;
}

static void videos_free(YtVideo *v, size_t n)
{
    if (!v) return;
    for (size_t i = 0; i < n; i++) {
        free(v[i].title);
        free(v[i].channel);
        free(v[i].description);
        free(v[i].picture);
    }
    free(v);
}

static void feed_clear(YouTube *yt)
{
    videos_free(yt->feed_videos, yt->feed_count);
    yt->feed_videos = NULL;
    yt->feed_count = 0;
    yt->feed_valid = 0;
    yt->feed_at = 0;
    yt->feed_cost = 0;
}

static void yt_forget(YouTube *yt, cJSON *cfg)
{
    yt->sign_in++;
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeAccess");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeRefresh");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeExpires");
    subs_clear(yt);
    feed_clear(yt);
}

static void yt_track_work(YouTube *yt, WorkId wid)
{
    if (!wid) return;
    ActiveWork *aw = malloc(sizeof *aw);
    if (!aw) return;
    aw->wid = wid;
    aw->next = yt->active_works;
    yt->active_works = aw;
}

static void yt_untrack_work(YouTube *yt, WorkId wid)
{
    if (!wid) return;
    ActiveWork **pp = &yt->active_works;
    while (*pp) {
        if ((*pp)->wid == wid) {
            ActiveWork *rm = *pp;
            *pp = rm->next;
            free(rm);
            return;
        }
        pp = &(*pp)->next;
    }
}

static void yt_release(YouTube *yt)
{
    if (!yt) return;
    if (--yt->refs > 0) return;

    pending_free(yt->pending);
    subs_clear(yt);
    feed_clear(yt);
    while (yt->active_works) {
        ActiveWork *aw = yt->active_works;
        yt->active_works = aw->next;
        free(aw);
    }
    free(yt);
}

/* ------------------------------------------------------------------ tracked HTTP helpers */

typedef struct {
    YouTube *yt;
    WorkId wid;
    HttpJsonCb cb;
    void *ctx;
} YtHttpCall;

static void on_yt_http_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    YtHttpCall *hc = ctx;
    YouTube *yt = hc->yt;
    yt_untrack_work(yt, hc->wid);
    HttpJsonCb cb = hc->cb;
    void *uctx = hc->ctx;
    free(hc);
    if (cb) cb(loop, resp, uctx);
    yt_release(yt);
}

static WorkId yt_oauth_post(YouTube *yt, const char *path, const KV *fields, size_t nfields,
                            HttpJsonCb cb, void *ctx)
{
    char *body = encode_form(fields, nfields);
    if (!body) return 0;

    StrBuf url;
    sb_init(&url);
    sb_printf(&url, "%s%s", yt->oauth_base, path);

    HttpClientHeader hdrs[1] = {
        { "Content-Type", "application/x-www-form-urlencoded" }
    };

    YtHttpCall *hc = calloc(1, sizeof *hc);
    if (!hc) {
        free(body);
        sb_free(&url);
        return 0;
    }
    hc->yt = yt;
    hc->cb = cb;
    hc->ctx = ctx;
    yt->refs++;

    WorkId wid = http_request_json_async(yt->work, yt->loop, "POST", url.data,
                                         hdrs, 1, body, strlen(body), 15000,
                                         on_yt_http_done, hc);
    free(body);
    sb_free(&url);
    if (!wid) {
        free(hc);
        yt_release(yt);
        return 0;
    }
    hc->wid = wid;
    yt_track_work(yt, wid);
    return wid;
}

static WorkId yt_api_http_get(YouTube *yt, const char *name, const KV *params, size_t nparams,
                              const char *bearer_tok, HttpJsonCb cb, void *ctx)
{
    char *q = encode_form(params, nparams);
    if (!q) return 0;

    StrBuf url;
    sb_init(&url);
    sb_printf(&url, "%s/%s?%s", yt->api_base, name, q);
    free(q);

    StrBuf auth;
    sb_init(&auth);
    sb_printf(&auth, "Bearer %s", bearer_tok);
    HttpClientHeader hdrs[1] = { { "Authorization", auth.data } };

    YtHttpCall *hc = calloc(1, sizeof *hc);
    if (!hc) {
        sb_free(&url);
        sb_free(&auth);
        return 0;
    }
    hc->yt = yt;
    hc->cb = cb;
    hc->ctx = ctx;
    yt->refs++;

    WorkId wid = http_request_json_async(yt->work, yt->loop, "GET", url.data,
                                         hdrs, 1, NULL, 0, 15000,
                                         on_yt_http_done, hc);
    sb_free(&url);
    sb_free(&auth);
    if (!wid) {
        free(hc);
        yt_release(yt);
        return 0;
    }
    hc->wid = wid;
    yt_track_work(yt, wid);
    return wid;
}

/* ------------------------------------------------------------------ tokens, OAuth & renewal */

static int yt_save_tokens(YouTube *yt, const cJSON *t)
{
    const char *at = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "access_token"));
    const char *rt = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(t, "refresh_token"));
    double exp_s = json_to_num(cJSON_GetObjectItemCaseSensitive(t, "expires_in"));
    if (exp_s <= 0.0) exp_s = 3600.0;

    cJSON *cfg = yt_read_cfg(yt);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeAccess");
    cJSON_AddStringToObject(cfg, "youtubeAccess", at ? at : "");
    if (rt && rt[0]) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeRefresh");
        cJSON_AddStringToObject(cfg, "youtubeRefresh", rt);
    }
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeExpires");
    cJSON_AddNumberToObject(cfg, "youtubeExpires", (double)(clock_now_ms() + (int64_t)(exp_s * 1000.0)));
    int rc = yt_write_cfg(yt, cfg);
    cJSON_Delete(cfg);
    return rc;
}

static void ended_by_google(YouTube *yt, const char *why)
{
    cJSON *cfg = yt_read_cfg(yt);
    yt_forget(yt, cfg);
    yt_write_cfg(yt, cfg);
    cJSON_Delete(cfg);
    snprintf(yt->error, sizeof yt->error, "%s",
             tr("Google ended the YouTube sign-in. Sign in again in Settings \xE2\x86\x92 Accounts"));
    yt_log(yt, "youtube: signed out by Google: %s", why ? why : "");
    yt_emit(yt, "featured");
}

static void renew_finish(YouTube *yt, const char *tok, int status, const char *err)
{
    yt->renewing = 0;
    RenewWaiter *waiters = yt->renew_waiters;
    yt->renew_waiters = NULL;

    yt->refs++;
    while (waiters) {
        RenewWaiter *next = waiters->next;
        if (waiters->cb) waiters->cb(tok, status, err, waiters->ctx);
        free(waiters);
        waiters = next;
    }
    yt_release(yt);
}

typedef struct {
    YouTube *yt;
    uint64_t was_sign_in;
} RenewCtx;

static void on_renew_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    RenewCtx *rc = ctx;
    YouTube *yt = rc->yt;
    uint64_t was = rc->was_sign_in;
    free(rc);

    if (yt->destroyed) {
        renew_finish(yt, NULL, 401, "destroyed");
        yt_release(yt);
        return;
    }
    if (yt->sign_in != was) {
        renew_finish(yt, NULL, 401, "YouTube isn\xE2\x80\x99t signed in");
        yt_release(yt);
        return;
    }
    if (resp->err != HTTP_OK) {
        renew_finish(yt, NULL, 0, resp->error[0] ? resp->error : "request failed");
        yt_release(yt);
        return;
    }

    const cJSON *j = resp->json;
    const char *at = j ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "access_token")) : NULL;
    if (resp->status == 200 && at && at[0]) {
        char *copy = strdup(at);
        yt_save_tokens(yt, j);
        renew_finish(yt, copy, 200, NULL);
        free(copy);
        yt_release(yt);
        return;
    }

    const char *jerr = j ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "error")) : NULL;
    if (jerr && (strcmp(jerr, "invalid_grant") == 0 ||
                 strcmp(jerr, "invalid_client") == 0 ||
                 strcmp(jerr, "unauthorized_client") == 0)) {
        ended_by_google(yt, jerr);
        renew_finish(yt, NULL, 401, "YouTube isn\xE2\x80\x99t signed in");
        yt_release(yt);
        return;
    }

    char msg[256];
    snprintf(msg, sizeof msg, "Google didn\xE2\x80\x99t renew the sign-in (%d %s)",
             resp->status, jerr ? jerr : "");
    renew_finish(yt, NULL, resp->status, msg);
    yt_release(yt);
}

static void get_token(YouTube *yt, void (*cb)(const char *tok, int status, const char *err, void *ctx), void *ctx)
{
    cJSON *cfg = yt_read_cfg(yt);
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    const char *ref = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeRefresh"));
    const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientId"));
    const char *sec = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientSecret"));
    int64_t exp = (int64_t)json_to_num(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeExpires"));

    if (!acc || !acc[0]) {
        cJSON_Delete(cfg);
        cb(NULL, 401, "YouTube isn\xE2\x80\x99t signed in", ctx);
        return;
    }
    if (clock_now_ms() < exp - 5LL * 60LL * 1000LL) {
        char *copy = strdup(acc);
        cJSON_Delete(cfg);
        cb(copy, 200, NULL, ctx);
        free(copy);
        return;
    }

    RenewWaiter *w = calloc(1, sizeof *w);
    if (!w) {
        cJSON_Delete(cfg);
        cb(NULL, 0, "out of memory", ctx);
        return;
    }
    w->cb = cb;
    w->ctx = ctx;

    if (yt->renewing) {
        cJSON_Delete(cfg);
        RenewWaiter **pp = &yt->renew_waiters;
        while (*pp) pp = &(*pp)->next;
        *pp = w;
        return;
    }

    yt->renewing = 1;
    yt->renew_waiters = w;

    if (!ref || !ref[0]) {
        cJSON_Delete(cfg);
        ended_by_google(yt, "no refresh token");
        renew_finish(yt, NULL, 401, "YouTube isn\xE2\x80\x99t signed in");
        return;
    }

    RenewCtx *rc = calloc(1, sizeof *rc);
    if (!rc) {
        cJSON_Delete(cfg);
        renew_finish(yt, NULL, 0, "out of memory");
        return;
    }
    rc->yt = yt;
    rc->was_sign_in = yt->sign_in;
    yt->refs++;

    KV fields[4] = {
        { "client_id", cid ? cid : "" },
        { "client_secret", sec ? sec : "" },
        { "refresh_token", ref },
        { "grant_type", "refresh_token" }
    };
    WorkId wid = yt_oauth_post(yt, "/token", fields, 4, on_renew_done, rc);
    cJSON_Delete(cfg);
    if (!wid) {
        free(rc);
        yt_release(yt);
        renew_finish(yt, NULL, 0, "request failed");
    }
}

/* ------------------------------------------------------------------ Data API call w/ single 401 retry */

typedef struct {
    YouTube *yt;
    char *name;
    KV *params;
    char **keys;
    char **vals;
    size_t nparams;
    int again;
    char *used_token;
    void (*cb)(cJSON *json, int status, const char *reason, const char *err, void *ctx);
    void *ctx;
} ApiReq;

static void api_req_free(ApiReq *ar)
{
    free(ar->name);
    for (size_t i = 0; i < ar->nparams; i++) {
        free(ar->keys[i]);
        free(ar->vals[i]);
    }
    free(ar->keys);
    free(ar->vals);
    free(ar->params);
    free(ar->used_token);
    free(ar);
}

static void api_req_start(ApiReq *ar);

static void on_api_http(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    ApiReq *ar = ctx;
    YouTube *yt = ar->yt;

    if (yt->destroyed) {
        void (*cb)(cJSON *, int, const char *, const char *, void *) = ar->cb;
        void *uctx = ar->ctx;
        api_req_free(ar);
        if (cb) cb(NULL, 0, "", "destroyed", uctx);
        yt_release(yt);
        return;
    }

    if (resp->err == HTTP_OK && resp->status == 200 && resp->json) {
        cJSON *json = resp->json;
        resp->json = NULL;
        void (*cb)(cJSON *, int, const char *, const char *, void *) = ar->cb;
        void *uctx = ar->ctx;
        api_req_free(ar);
        if (cb) cb(json, 200, "", NULL, uctx);
        else cJSON_Delete(json);
        yt_release(yt);
        return;
    }

    if (resp->err == HTTP_OK && resp->status == 401 && !ar->again) {
        cJSON *cfg = yt_read_cfg(yt);
        const char *cur = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
        if (cur && ar->used_token && strcmp(cur, ar->used_token) == 0) {
            cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeExpires");
            cJSON_AddNumberToObject(cfg, "youtubeExpires", 0);
            yt_write_cfg(yt, cfg);
        }
        cJSON_Delete(cfg);
        ar->again = 1;
        free(ar->used_token);
        ar->used_token = NULL;
        api_req_start(ar);
        return;
    }

    char reason[128] = "";
    char msg[256] = "";
    int status = resp->status;
    if (resp->err != HTTP_OK) {
        snprintf(msg, sizeof msg, "%s", resp->error[0] ? resp->error : "request failed");
    } else {
        const cJSON *e = resp->json ? cJSON_GetObjectItemCaseSensitive(resp->json, "error") : NULL;
        const cJSON *errs = cJSON_IsObject(e) ? cJSON_GetObjectItemCaseSensitive(e, "errors") : NULL;
        const cJSON *e0 = (cJSON_IsArray(errs) && cJSON_GetArraySize(errs) > 0)
            ? cJSON_GetArrayItem(errs, 0) : NULL;
        const char *r = cJSON_IsObject(e0)
            ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(e0, "reason")) : NULL;
        if (r) snprintf(reason, sizeof reason, "%s", r);
        if (reason[0]) snprintf(msg, sizeof msg, "YouTube %s: %d %s", ar->name, status, reason);
        else snprintf(msg, sizeof msg, "YouTube %s: %d", ar->name, status);
    }

    void (*cb)(cJSON *, int, const char *, const char *, void *) = ar->cb;
    void *uctx = ar->ctx;
    api_req_free(ar);
    if (cb) cb(NULL, status, reason, msg, uctx);
    yt_release(yt);
}

static void on_api_token(const char *tok, int status, const char *err, void *ctx)
{
    ApiReq *ar = ctx;
    YouTube *yt = ar->yt;
    if (yt->destroyed || !tok || !tok[0]) {
        void (*cb)(cJSON *, int, const char *, const char *, void *) = ar->cb;
        void *uctx = ar->ctx;
        api_req_free(ar);
        if (cb) cb(NULL, status, "", err ? err : "not signed in", uctx);
        yt_release(yt);
        return;
    }
    ar->used_token = strdup(tok);
    if (!yt_api_http_get(yt, ar->name, ar->params, ar->nparams, tok, on_api_http, ar)) {
        void (*cb)(cJSON *, int, const char *, const char *, void *) = ar->cb;
        void *uctx = ar->ctx;
        api_req_free(ar);
        if (cb) cb(NULL, 0, "", "request failed", uctx);
        yt_release(yt);
    }
}

static void api_req_start(ApiReq *ar)
{
    get_token(ar->yt, on_api_token, ar);
}

static void yt_api_call(YouTube *yt, const char *name, const KV *params, size_t nparams,
                        void (*cb)(cJSON *json, int status, const char *reason, const char *err, void *ctx),
                        void *ctx)
{
    ApiReq *ar = calloc(1, sizeof *ar);
    if (!ar) {
        cb(NULL, 0, "", "out of memory", ctx);
        return;
    }
    ar->yt = yt;
    ar->name = strdup(name);
    ar->cb = cb;
    ar->ctx = ctx;
    if (nparams > 0) {
        ar->params = calloc(nparams, sizeof *ar->params);
        ar->keys = calloc(nparams, sizeof *ar->keys);
        ar->vals = calloc(nparams, sizeof *ar->vals);
        ar->nparams = nparams;
        for (size_t i = 0; i < nparams; i++) {
            ar->keys[i] = strdup(params[i].k ? params[i].k : "");
            ar->vals[i] = strdup(params[i].v ? params[i].v : "");
            ar->params[i].k = ar->keys[i];
            ar->params[i].v = ar->vals[i];
        }
    }
    yt->refs++;
    api_req_start(ar);
}

/* ------------------------------------------------------------------ Feed fetch & refresh */

typedef struct {
    char id[16];
    int64_t at;
    int is_long;
} CandVideo;

struct FeedJob {
    YouTube *yt;
    uint64_t was_sign_in;
    int cost;

    /* subscriptions stage */
    char **chan_ids;
    size_t chan_count;
    size_t chan_cap;
    char next_page[256];

    /* channelVideos stage (up to YT_PARALLEL concurrent workers) */
    size_t next_chan;
    size_t active_chans;
    int failed;
    char err_msg[256];

    /* collected candidate videos */
    CandVideo *cands;
    size_t cand_count;
    size_t cand_cap;
};

static void feed_job_free(FeedJob *fj)
{
    if (!fj) return;
    for (size_t i = 0; i < fj->chan_count; i++) free(fj->chan_ids[i]);
    free(fj->chan_ids);
    free(fj->cands);
    free(fj);
}

static char *join_video_ids(const YtVideo *v, size_t n)
{
    StrBuf sb;
    sb_init(&sb);
    for (size_t i = 0; i < n; i++) {
        if (i > 0) sb_putc(&sb, ',');
        sb_puts(&sb, v[i].id);
    }
    return sb_take(&sb);
}

static void refresh_complete(FeedJob *fj, YtVideo *videos, size_t nvideos, int ok, const char *err_msg)
{
    YouTube *yt = fj->yt;
    size_t nchans = fj->chan_count;
    int cost = fj->cost;
    uint64_t was = fj->was_sign_in;

    if (yt->fetching == fj) yt->fetching = NULL;
    feed_job_free(fj);

    int success = 0;
    if (!yt->destroyed) {
        if (ok && yt->sign_in == was) {
            char *before = join_video_ids(yt->feed_videos, yt->feed_count);
            char *after = join_video_ids(videos, nvideos);
            int changed = strcmp(before ? before : "", after ? after : "") != 0;
            free(before);
            free(after);

            videos_free(yt->feed_videos, yt->feed_count);
            yt->feed_videos = videos;
            yt->feed_count = nvideos;
            yt->feed_valid = 1;
            yt->feed_at = clock_now_ms();
            yt->feed_cost = cost;
            yt->failed_at = 0;
            yt_log(yt, "youtube: %zu videos from %zu channels (%d units)", nvideos, nchans, cost);
            if (changed) yt_emit(yt, "featured");
            success = 1;
        } else {
            videos_free(videos, nvideos);
            yt->failed_at = clock_now_ms();
            const char *why = (ok && yt->sign_in != was)
                ? "YouTube isn\xE2\x80\x99t signed in"
                : (err_msg && err_msg[0] ? err_msg : "failed");
            yt_log(yt, "youtube: list not updated: %s", why);
        }
    } else {
        videos_free(videos, nvideos);
    }

    RefreshWaiter *waiters = yt->refresh_waiters;
    yt->refresh_waiters = NULL;
    yt->refs++;
    while (waiters) {
        RefreshWaiter *next = waiters->next;
        if (!waiters->cancelled && waiters->cb) waiters->cb(success, waiters->ctx);
        free(waiters);
        waiters = next;
    }
    yt_release(yt);
    yt_release(yt); /* balances fj's ref */
}

static void on_videos_done(cJSON *json, int status, const char *reason, const char *err, void *ctx)
{
    (void)status;
    (void)reason;
    FeedJob *fj = ctx;
    if (fj->yt->destroyed || !json) {
        if (json) cJSON_Delete(json);
        refresh_complete(fj, NULL, 0, 0, err ? err : "videos failed");
        return;
    }

    const cJSON *items = cJSON_GetObjectItemCaseSensitive(json, "items");
    int nitems = cJSON_IsArray(items) ? cJSON_GetArraySize(items) : 0;

    YtVideo *out = calloc(YT_MAX_ITEMS, sizeof *out);
    size_t nout = 0;
    size_t top = fj->cand_count < 50 ? fj->cand_count : 50;

    for (size_t i = 0; i < top && nout < YT_MAX_ITEMS; i++) {
        const CandVideo *c = &fj->cands[i];
        const cJSON *found = NULL;
        for (int j = 0; j < nitems; j++) {
            const cJSON *v = cJSON_GetArrayItem(items, j);
            const char *vid = cJSON_IsObject(v)
                ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(v, "id")) : NULL;
            if (vid && strcmp(vid, c->id) == 0) { found = v; break; }
        }
        if (!found) continue;
        const cJSON *sn = cJSON_GetObjectItemCaseSensitive(found, "snippet");
        const cJSON *cd = cJSON_GetObjectItemCaseSensitive(found, "contentDetails");
        if (!cJSON_IsObject(sn) || !cJSON_IsObject(cd)) continue;
        const char *lbc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sn, "liveBroadcastContent"));
        if (!lbc || strcmp(lbc, "none") != 0) continue;

        int seconds = yt_duration(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cd, "duration")));
        if (seconds <= (c->is_long ? YT_SHORT_S : YT_MAYBE_SHORT_S)) continue;

        const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sn, "title"));
        const char *chan = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sn, "channelTitle"));
        const char *desc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sn, "description"));
        const char *pic = best_https_thumbnail(cJSON_GetObjectItemCaseSensitive(sn, "thumbnails"));

        snprintf(out[nout].id, sizeof out[nout].id, "%s", c->id);
        out[nout].title = strdup(title ? title : "");
        out[nout].channel = strdup(chan ? chan : "");
        out[nout].description = strdup(desc ? desc : "");
        out[nout].seconds = seconds;
        out[nout].at = c->at;
        out[nout].picture = strdup(pic ? pic : "");
        nout++;
    }

    cJSON_Delete(json);
    refresh_complete(fj, out, nout, 1, NULL);
}

static int cmp_cand_at_desc(const void *pa, const void *pb)
{
    const CandVideo *a = pa, *b = pb;
    if (b->at != a->at) return b->at > a->at ? 1 : -1;
    return 0;
}

static void start_videos_stage(FeedJob *fj)
{
    if (fj->cand_count == 0) {
        refresh_complete(fj, NULL, 0, 1, NULL);
        return;
    }
    if (fj->cand_count > 1) {
        stable_sort(fj->cands, fj->cand_count, sizeof *fj->cands, cmp_cand_at_desc);
    }
    size_t top = fj->cand_count < 50 ? fj->cand_count : 50;
    StrBuf ids;
    sb_init(&ids);
    for (size_t i = 0; i < top; i++) {
        if (i > 0) sb_putc(&ids, ',');
        sb_puts(&ids, fj->cands[i].id);
    }
    fj->cost++;
    KV params[3] = {
        { "part", "snippet,contentDetails" },
        { "id", ids.data },
        { "maxResults", "50" }
    };
    yt_api_call(fj->yt, "videos", params, 3, on_videos_done, fj);
    sb_free(&ids);
}

static void add_candidate(FeedJob *fj, const char *vid, int64_t at, int is_long)
{
    for (size_t i = 0; i < fj->cand_count; i++) {
        if (strcmp(fj->cands[i].id, vid) == 0) return;
    }
    if (fj->cand_count == fj->cand_cap) {
        size_t nc = fj->cand_cap ? fj->cand_cap * 2 : 64;
        CandVideo *arr = realloc(fj->cands, nc * sizeof *arr);
        if (!arr) return;
        fj->cands = arr;
        fj->cand_cap = nc;
    }
    snprintf(fj->cands[fj->cand_count].id, sizeof fj->cands[0].id, "%s", vid);
    fj->cands[fj->cand_count].at = at;
    fj->cands[fj->cand_count].is_long = is_long;
    fj->cand_count++;
}

typedef struct {
    FeedJob *fj;
    char chan_suffix[24]; /* 22 chars after "UC" */
    int attempt;          /* 0 = UULF (long), 1 = UU (all uploads) */
} ChanReq;

static void pump_channels(FeedJob *fj);

static void on_chan_playlist_done(cJSON *json, int status, const char *reason, const char *err, void *ctx)
{
    ChanReq *cr = ctx;
    FeedJob *fj = cr->fj;

    if (fj->yt->destroyed) {
        free(cr);
        fj->active_chans--;
        fj->failed = 1;
        if (fj->active_chans == 0) refresh_complete(fj, NULL, 0, 0, "destroyed");
        return;
    }

    if (json) {
        const cJSON *items = cJSON_GetObjectItemCaseSensitive(json, "items");
        if (cJSON_IsArray(items)) {
            int n = cJSON_GetArraySize(items);
            for (int i = 0; i < n; i++) {
                const cJSON *it = cJSON_GetArrayItem(items, i);
                const cJSON *cd = cJSON_IsObject(it)
                    ? cJSON_GetObjectItemCaseSensitive(it, "contentDetails") : NULL;
                if (!cJSON_IsObject(cd)) continue;
                const char *vid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cd, "videoId"));
                const char *pub = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cd, "videoPublishedAt"));
                int64_t at = parse_iso8601_ms(pub);
                if (is_valid_video_id(vid) && at > 0) {
                    add_candidate(fj, vid, at, cr->attempt == 0);
                }
            }
        }
        cJSON_Delete(json);
        free(cr);
        fj->active_chans--;
        pump_channels(fj);
        return;
    }

    int skippable = (status == 404) ||
                    (reason && (strcmp(reason, "playlistItemsNotAccessible") == 0 ||
                                strcmp(reason, "playlistOperationUnsupported") == 0));
    if (skippable && cr->attempt == 0) {
        cr->attempt = 1;
        char pl[32];
        snprintf(pl, sizeof pl, "UU%s", cr->chan_suffix);
        fj->cost++;
        KV params[3] = {
            { "part", "contentDetails" },
            { "playlistId", pl },
            { "maxResults", "3" }
        };
        yt_api_call(fj->yt, "playlistItems", params, 3, on_chan_playlist_done, cr);
        return;
    }

    if (!skippable && !fj->failed) {
        fj->failed = 1;
        snprintf(fj->err_msg, sizeof fj->err_msg, "%s", err ? err : "playlistItems failed");
    }

    free(cr);
    fj->active_chans--;
    pump_channels(fj);
}

static void pump_channels(FeedJob *fj)
{
    while (!fj->failed && !fj->yt->destroyed &&
           fj->active_chans < YT_PARALLEL && fj->next_chan < fj->chan_count) {
        const char *ch = fj->chan_ids[fj->next_chan++];
        ChanReq *cr = calloc(1, sizeof *cr);
        if (!cr) {
            fj->failed = 1;
            snprintf(fj->err_msg, sizeof fj->err_msg, "out of memory");
            break;
        }
        cr->fj = fj;
        snprintf(cr->chan_suffix, sizeof cr->chan_suffix, "%s", ch + 2);
        cr->attempt = 0;

        char pl[32];
        snprintf(pl, sizeof pl, "UULF%s", cr->chan_suffix);
        fj->cost++;
        fj->active_chans++;

        KV params[3] = {
            { "part", "contentDetails" },
            { "playlistId", pl },
            { "maxResults", "3" }
        };
        yt_api_call(fj->yt, "playlistItems", params, 3, on_chan_playlist_done, cr);
    }

    if (fj->active_chans == 0) {
        if (fj->failed || fj->yt->destroyed) {
            refresh_complete(fj, NULL, 0, 0, fj->err_msg);
        } else {
            start_videos_stage(fj);
        }
    }
}

static void start_subs_page(FeedJob *fj);

static void on_subs_page_done(cJSON *json, int status, const char *reason, const char *err, void *ctx)
{
    (void)status;
    (void)reason;
    FeedJob *fj = ctx;
    YouTube *yt = fj->yt;

    if (yt->destroyed || !json) {
        if (json) cJSON_Delete(json);
        refresh_complete(fj, NULL, 0, 0, err ? err : "subscriptions failed");
        return;
    }

    const cJSON *items = cJSON_GetObjectItemCaseSensitive(json, "items");
    if (cJSON_IsArray(items)) {
        int n = cJSON_GetArraySize(items);
        for (int i = 0; i < n; i++) {
            const cJSON *s = cJSON_GetArrayItem(items, i);
            const cJSON *sn = cJSON_IsObject(s) ? cJSON_GetObjectItemCaseSensitive(s, "snippet") : NULL;
            const cJSON *rid = cJSON_IsObject(sn) ? cJSON_GetObjectItemCaseSensitive(sn, "resourceId") : NULL;
            const char *cid = cJSON_IsObject(rid)
                ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(rid, "channelId")) : NULL;
            if (!is_valid_channel_id(cid)) continue;
            int dup = 0;
            for (size_t j = 0; j < fj->chan_count; j++) {
                if (strcmp(fj->chan_ids[j], cid) == 0) { dup = 1; break; }
            }
            if (dup) continue;
            if (fj->chan_count == fj->chan_cap) {
                size_t nc = fj->chan_cap ? fj->chan_cap * 2 : 64;
                char **arr = realloc(fj->chan_ids, nc * sizeof *arr);
                if (!arr) break;
                fj->chan_ids = arr;
                fj->chan_cap = nc;
            }
            fj->chan_ids[fj->chan_count++] = strdup(cid);
        }
    }

    const char *np = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "nextPageToken"));
    snprintf(fj->next_page, sizeof fj->next_page, "%s", np ? np : "");
    cJSON_Delete(json);

    if (fj->next_page[0] && fj->chan_count < YT_MAX_CHANNELS) {
        start_subs_page(fj);
        return;
    }

    if (yt->sign_in != fj->was_sign_in) {
        refresh_complete(fj, NULL, 0, 0, "YouTube isn\xE2\x80\x99t signed in");
        return;
    }

    /* Truncate to MAX_CHANNELS and cache subscriptions for 6 hours. */
    if (fj->chan_count > YT_MAX_CHANNELS) {
        for (size_t i = YT_MAX_CHANNELS; i < fj->chan_count; i++) free(fj->chan_ids[i]);
        fj->chan_count = YT_MAX_CHANNELS;
    }
    subs_clear(yt);
    if (fj->chan_count > 0) {
        yt->subs_ids = calloc(fj->chan_count, sizeof *yt->subs_ids);
        for (size_t i = 0; i < fj->chan_count; i++) yt->subs_ids[i] = strdup(fj->chan_ids[i]);
        yt->subs_count = fj->chan_count;
    }
    yt->subs_at = clock_now_ms();

    pump_channels(fj);
}

static void start_subs_page(FeedJob *fj)
{
    fj->cost++;
    KV params[5];
    size_t n = 0;
    params[n++] = (KV){ "part", "snippet" };
    params[n++] = (KV){ "mine", "true" };
    params[n++] = (KV){ "maxResults", "50" };
    params[n++] = (KV){ "order", "relevance" };
    if (fj->next_page[0]) params[n++] = (KV){ "pageToken", fj->next_page };
    yt_api_call(fj->yt, "subscriptions", params, n, on_subs_page_done, fj);
}

static RefreshWaiter *start_refresh(YouTube *yt, void (*cb)(int ok, void *ctx), void *ctx)
{
    RefreshWaiter *w = NULL;
    if (cb) {
        w = calloc(1, sizeof *w);
        if (w) {
            w->cb = cb;
            w->ctx = ctx;
            RefreshWaiter **pp = &yt->refresh_waiters;
            while (*pp) pp = &(*pp)->next;
            *pp = w;
        }
    }

    if (yt->fetching) return w;

    FeedJob *fj = calloc(1, sizeof *fj);
    if (!fj) {
        if (w) w->cancelled = 1;
        return NULL;
    }
    fj->yt = yt;
    fj->was_sign_in = yt->sign_in;
    yt->fetching = fj;
    yt->refs++;

    if (yt->subs_at && clock_now_ms() - yt->subs_at < YT_SUBS_MS) {
        if (yt->subs_count > 0) {
            fj->chan_ids = calloc(yt->subs_count, sizeof *fj->chan_ids);
            for (size_t i = 0; i < yt->subs_count; i++) fj->chan_ids[i] = strdup(yt->subs_ids[i]);
            fj->chan_count = yt->subs_count;
            fj->chan_cap = yt->subs_count;
        }
        pump_channels(fj);
    } else {
        start_subs_page(fj);
    }
    return w;
}

/* ------------------------------------------------------------------ Device OAuth polling */

static void schedule_poll(YouTube *yt, PendingAuth *p);

typedef struct {
    YouTube *yt;
    PendingAuth *p;
} PollCtx;

static void on_poll_http(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    PollCtx *pc = ctx;
    YouTube *yt = pc->yt;
    PendingAuth *p = pc->p;
    free(pc);

    if (yt->destroyed || yt->pending != p) {
        yt_release(yt);
        return;
    }

    if (resp->err != HTTP_OK) {
        yt_log(yt, "youtube: poll error %s", resp->error[0] ? resp->error : "request failed");
        schedule_poll(yt, p);
        yt_release(yt);
        return;
    }

    const cJSON *j = resp->json;
    const char *at = j ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "access_token")) : NULL;
    if (resp->status == 200 && at && at[0]) {
        if (yt_save_tokens(yt, j) < 0) {
            yt_log(yt, "youtube: save tokens error");
            pending_free(yt->pending);
            yt->pending = NULL;
            yt_release(yt);
            return;
        }
        pending_free(yt->pending);
        yt->pending = NULL;
        yt_log(yt, "youtube: connected");
        start_refresh(yt, NULL, NULL);
        yt_release(yt);
        return;
    }

    const char *jerr = j ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "error")) : NULL;
    if (jerr && strcmp(jerr, "slow_down") == 0) {
        p->interval_s += 5.0;
    } else if (!jerr || strcmp(jerr, "authorization_pending") != 0) {
        pending_free(yt->pending);
        yt->pending = NULL;
        if (jerr && strcmp(jerr, "access_denied") == 0) {
            snprintf(yt->error, sizeof yt->error, "%s",
                     tr("You said no on your phone, so YouTube isn\xE2\x80\x99t connected"));
        } else if (jerr && strcmp(jerr, "invalid_client") == 0) {
            snprintf(yt->error, sizeof yt->error, "%s",
                     tr("Google didn\xE2\x80\x99t take the client\xE2\x80\x99s secret. Paste it again on the keys page"));
        } else if (jerr && (strcmp(jerr, "expired_token") == 0 || strcmp(jerr, "invalid_grant") == 0)) {
            yt->error[0] = '\0';
        } else {
            char stbuf[16];
            snprintf(stbuf, sizeof stbuf, "%d", resp->status);
            char *msg = lang_fmt_dup(tr("Google stopped the sign-in (%s)"), (jerr && jerr[0]) ? jerr : stbuf);
            snprintf(yt->error, sizeof yt->error, "%s", msg ? msg : "");
            free(msg);
        }
        yt_log(yt, "youtube: sign-in ended: %d %s", resp->status, jerr ? jerr : "");
        yt_release(yt);
        return;
    }

    schedule_poll(yt, p);
    yt_release(yt);
}

static void on_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    YouTube *yt = ctx;
    yt->poll_timer = 0;
    if (yt->destroyed || !yt->pending) return;

    PendingAuth *p = yt->pending;
    if (clock_now_ms() > p->expires_at) {
        pending_free(yt->pending);
        yt->pending = NULL;
        return;
    }

    PollCtx *pc = calloc(1, sizeof *pc);
    if (!pc) return;
    pc->yt = yt;
    pc->p = p;
    yt->refs++;

    KV fields[4] = {
        { "client_id", p->client_id },
        { "client_secret", p->secret },
        { "device_code", p->device },
        { "grant_type", "urn:ietf:params:oauth:grant-type:device_code" }
    };
    if (!yt_oauth_post(yt, "/token", fields, 4, on_poll_http, pc)) {
        free(pc);
        yt_release(yt);
    }
}

static void schedule_poll(YouTube *yt, PendingAuth *p)
{
    if (yt->poll_timer) loop_timer_cancel(yt->loop, yt->poll_timer);
    int64_t ms = (int64_t)ceil(p->interval_s * 1000.0);
    if (ms < 1) ms = 1;
    yt->poll_timer = loop_timer_add(yt->loop, ms, 0, on_poll_timer, yt);
}

/* ------------------------------------------------------------------ public methods */

cJSON *youtube_status(YouTube *yt)
{
    cJSON *o = cJSON_CreateObject();
    if (!yt) {
        cJSON_AddBoolToObject(o, "configured", 0);
        cJSON_AddBoolToObject(o, "connected", 0);
        cJSON_AddNullToObject(o, "pending");
        cJSON_AddStringToObject(o, "error", "");
        return o;
    }
    if (yt->pending && clock_now_ms() > yt->pending->expires_at) {
        if (yt->poll_timer) {
            loop_timer_cancel(yt->loop, yt->poll_timer);
            yt->poll_timer = 0;
        }
        pending_free(yt->pending);
        yt->pending = NULL;
    }

    cJSON *cfg = yt_read_cfg(yt);
    const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientId"));
    const char *sec = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientSecret"));
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));

    cJSON_AddBoolToObject(o, "configured", cid && cid[0] && sec && sec[0]);
    cJSON_AddBoolToObject(o, "connected", acc && acc[0]);
    if (yt->pending) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "code", yt->pending->code);
        cJSON_AddStringToObject(p, "url", yt->pending->url);
        cJSON_AddItemToObject(o, "pending", p);
    } else {
        cJSON_AddNullToObject(o, "pending");
    }
    cJSON_AddStringToObject(o, "error", yt->error);
    cJSON_Delete(cfg);
    return o;
}

cJSON *youtube_setup(YouTube *yt, const char *client_id, const char *secret,
                     LangProblem **out_err)
{
    if (out_err) *out_err = NULL;
    if (!yt) return NULL;
    char *id = strdup_trimmed(client_id);
    char *sec = strdup_trimmed(secret);
    if (!is_valid_client_id(id)) {
        free(id);
        free(sec);
        if (out_err) {
            *out_err = problem_raw(tn("That isn\xE2\x80\x99t a Google OAuth Client ID: one ends in .apps.googleusercontent.com"));
        }
        return NULL;
    }
    if (!sec[0]) {
        free(id);
        free(sec);
        if (out_err) {
            *out_err = problem_raw(tn("YouTube needs the client\xE2\x80\x99s secret too"));
        }
        return NULL;
    }

    cJSON *cfg = yt_read_cfg(yt);
    const char *old_acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    int was = old_acc && old_acc[0];
    const char *old_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientId"));
    if (!old_id || strcmp(old_id, id) != 0) yt_forget(yt, cfg);

    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeClientId");
    cJSON_AddStringToObject(cfg, "youtubeClientId", id);
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeClientSecret");
    cJSON_AddStringToObject(cfg, "youtubeClientSecret", sec);
    yt_write_cfg(yt, cfg);

    const char *now_acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    int now = now_acc && now_acc[0];
    cJSON_Delete(cfg);
    free(id);
    free(sec);

    yt->error[0] = '\0';
    if (was && !now) yt_emit(yt, "featured");
    return youtube_status(yt);
}

static void format_refusal(const HttpJsonResp *resp, char *out, size_t cap)
{
    const cJSON *j = resp->json;
    const char *why = j ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "error")) : NULL;
    if (!why || !why[0]) {
        why = j ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(j, "error_code")) : NULL;
    }
    if (!why) why = "";

    if (strcmp(why, "invalid_client") == 0) {
        snprintf(out, cap, "%s",
                 tr("Google doesn\xE2\x80\x99t know that client. It must be a \xE2\x80\x9CTVs and Limited Input devices\xE2\x80\x9D client"));
    } else if (strcmp(why, "rate_limit_exceeded") == 0) {
        snprintf(out, cap, "%s",
                 tr("Google has had too many sign-ins from this client. Try again later"));
    } else if (strcmp(why, "invalid_scope") == 0 || strcmp(why, "unauthorized_client") == 0) {
        snprintf(out, cap, "%s",
                 tr("That client can\xE2\x80\x99t sign in on a TV. Make it a \xE2\x80\x9CTVs and Limited Input devices\xE2\x80\x9D client"));
    } else {
        char stbuf[16];
        snprintf(stbuf, sizeof stbuf, "%d", resp->status);
        char *msg = lang_fmt_dup(tr("Google didn\xE2\x80\x99t start the sign-in (%s)"), why[0] ? why : stbuf);
        snprintf(out, cap, "%s", msg ? msg : "");
        free(msg);
    }
}

typedef struct {
    YouTube *yt;
    char *client_id;
    char *secret;
    YouTubeJsonCb cb;
    void *ctx;
} StartDeviceCtx;

static void on_device_code_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    StartDeviceCtx *sd = ctx;
    YouTube *yt = sd->yt;
    YouTubeJsonCb cb = sd->cb;
    void *uctx = sd->ctx;

    if (yt->destroyed) {
        free(sd->client_id);
        free(sd->secret);
        free(sd);
        yt_release(yt);
        return;
    }

    if (resp->err != HTTP_OK) {
        char *msg = lang_fmt_dup(tr("Couldn\xE2\x80\x99t reach Google: %s"),
                                 resp->error[0] ? resp->error : "request failed");
        snprintf(yt->error, sizeof yt->error, "%s", msg ? msg : "");
        free(msg);
        yt_log(yt, "youtube: Couldn\xE2\x80\x99t reach Google: %s", resp->error);
        free(sd->client_id);
        free(sd->secret);
        free(sd);
        if (cb) cb(youtube_status(yt), uctx);
        yt_release(yt);
        return;
    }

    const cJSON *d = resp->json;
    const char *dc = d ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "device_code")) : NULL;
    const char *uc = d ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "user_code")) : NULL;

    if (resp->status != 200 || !dc || !dc[0] || !uc || !uc[0]) {
        format_refusal(resp, yt->error, sizeof yt->error);
        const char *why = d ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "error")) : NULL;
        if (!why) why = d ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "error_code")) : NULL;
        yt_log(yt, "youtube: no code: %d %s", resp->status, why ? why : "");
        free(sd->client_id);
        free(sd->secret);
        free(sd);
        if (cb) cb(youtube_status(yt), uctx);
        yt_release(yt);
        return;
    }

    const char *vurl = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "verification_url"));
    if (!vurl || !vurl[0]) vurl = "https://www.google.com/device";
    if (strncmp(vurl, "https://", 8) == 0) vurl += 8;
    else if (strncmp(vurl, "http://", 7) == 0) vurl += 7;
    if (strncmp(vurl, "www.", 4) == 0) vurl += 4;

    double exp_s = json_to_num(cJSON_GetObjectItemCaseSensitive(d, "expires_in"));
    if (exp_s <= 0.0) exp_s = 1800.0;
    double interval_s = json_to_num(cJSON_GetObjectItemCaseSensitive(d, "interval"));
    if (interval_s <= 0.0) interval_s = 5.0;

    PendingAuth *p = calloc(1, sizeof *p);
    snprintf(p->code, sizeof p->code, "%s", uc);
    snprintf(p->url, sizeof p->url, "%s", vurl);
    snprintf(p->device, sizeof p->device, "%s", dc);
    p->expires_at = clock_now_ms() + (int64_t)(exp_s * 1000.0);
    p->interval_s = interval_s;
    p->client_id = sd->client_id;
    p->secret = sd->secret;
    free(sd);

    if (yt->poll_timer) {
        loop_timer_cancel(yt->loop, yt->poll_timer);
        yt->poll_timer = 0;
    }
    pending_free(yt->pending);
    yt->pending = p;
    yt_log(yt, "youtube: sign-in code issued");
    schedule_poll(yt, p);

    if (cb) cb(youtube_status(yt), uctx);
    yt_release(yt);
}

void youtube_start_device(YouTube *yt, YouTubeJsonCb cb, void *ctx)
{
    if (!yt || yt->destroyed || !cb) return;

    if (yt->poll_timer) {
        loop_timer_cancel(yt->loop, yt->poll_timer);
        yt->poll_timer = 0;
    }
    pending_free(yt->pending);
    yt->pending = NULL;
    yt->error[0] = '\0';

    cJSON *cfg = yt_read_cfg(yt);
    const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientId"));
    const char *sec = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientSecret"));
    if (!cid || !cid[0] || !sec || !sec[0]) {
        cJSON_Delete(cfg);
        snprintf(yt->error, sizeof yt->error, "%s",
                 tr("YouTube isn\xE2\x80\x99t set up: add its client on the keys page first"));
        cb(youtube_status(yt), ctx);
        return;
    }

    StartDeviceCtx *sd = calloc(1, sizeof *sd);
    if (!sd) {
        cJSON_Delete(cfg);
        cb(youtube_status(yt), ctx);
        return;
    }
    sd->yt = yt;
    sd->client_id = strdup(cid);
    sd->secret = strdup(sec);
    sd->cb = cb;
    sd->ctx = ctx;
    cJSON_Delete(cfg);
    yt->refs++;

    KV fields[2] = {
        { "client_id", sd->client_id },
        { "scope", YT_SCOPE }
    };
    if (!yt_oauth_post(yt, "/device/code", fields, 2, on_device_code_done, sd)) {
        free(sd->client_id);
        free(sd->secret);
        free(sd);
        yt_release(yt);
        cb(youtube_status(yt), ctx);
    }
}

static int64_t yt_good_for_ms(const YouTube *yt)
{
    int64_t quota = ((int64_t)yt->feed_cost * YT_DAY_MS + YT_DAILY_UNITS - 1) / YT_DAILY_UNITS;
    return quota > YT_FEED_MIN_MS ? quota : YT_FEED_MIN_MS;
}

static cJSON *build_featured_shelf(YouTube *yt)
{
    cJSON *cfg = yt_read_cfg(yt);
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    int signed_in = acc && acc[0];
    cJSON_Delete(cfg);

    if (!yt->feed_valid || yt->feed_count == 0 || !signed_in) return NULL;

    int64_t now = clock_now_ms();
    cJSON *items = cJSON_CreateArray();
    for (size_t i = 0; i < yt->feed_count; i++) {
        const YtVideo *v = &yt->feed_videos[i];
        char id_str[24];
        snprintf(id_str, sizeof id_str, "yt:%s", v->id);
        char *name = yt_fit(v->title, 190);
        char *genre = yt_fit(v->channel, 60);
        char *overview = yt_blurb(v->description);
        char *pt = yt_play_time(v->seconds);
        char *ag = yt_age(now - v->at);
        StrBuf note;
        sb_init(&note);
        sb_printf(&note, "%s  \xC2\xB7  %s", pt ? pt : "", ag ? ag : "");

        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", id_str);
        cJSON_AddStringToObject(it, "name", name ? name : "");
        cJSON_AddStringToObject(it, "type", "");
        cJSON_AddStringToObject(it, "genre", genre ? genre : "");
        cJSON_AddNumberToObject(it, "year", 0);
        cJSON_AddNumberToObject(it, "rating", 0);
        cJSON_AddStringToObject(it, "overview", overview ? overview : "");
        cJSON_AddStringToObject(it, "note", note.data ? note.data : "");
        cJSON_AddStringToObject(it, "background", v->picture ? v->picture : "");
        cJSON_AddStringToObject(it, "logo", "");
        cJSON_AddItemToArray(items, it);

        free(name);
        free(genre);
        free(overview);
        free(pt);
        free(ag);
        sb_free(&note);
    }

    cJSON *shelf = cJSON_CreateObject();
    cJSON_AddStringToObject(shelf, "kind", "subscriptions");
    cJSON_AddStringToObject(shelf, "provider", "");
    cJSON_AddItemToObject(shelf, "items", items);
    return shelf;
}

static void featured_wait_unlink(YouTube *yt, FeaturedWait *fw)
{
    FeaturedWait **pp = &yt->featured_waits;
    while (*pp) {
        if (*pp == fw) {
            *pp = fw->next;
            fw->next = NULL;
            return;
        }
        pp = &(*pp)->next;
    }
}

static void featured_wait_finish(FeaturedWait *fw)
{
    if (fw->settled) return;
    fw->settled = 1;
    YouTube *yt = fw->yt;
    featured_wait_unlink(yt, fw);
    if (fw->timer) {
        loop_timer_cancel(yt->loop, fw->timer);
        fw->timer = 0;
    }
    if (fw->rw) {
        fw->rw->cancelled = 1;
        fw->rw = NULL;
    }
    YouTubeJsonCb cb = fw->cb;
    void *ctx = fw->ctx;
    free(fw);
    if (!yt->destroyed && cb) {
        cb(build_featured_shelf(yt), ctx);
    }
}

static void on_featured_refresh_done(int ok, void *ctx)
{
    (void)ok;
    FeaturedWait *fw = ctx;
    fw->rw = NULL;
    featured_wait_finish(fw);
}

static void on_featured_first_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    FeaturedWait *fw = ctx;
    fw->timer = 0;
    featured_wait_finish(fw);
}

void youtube_featured(YouTube *yt, const char *app_id, YouTubeJsonCb cb, void *ctx)
{
    if (!yt || yt->destroyed || !cb) return;
    if (!app_id || strcmp(app_id, YT_APP) != 0) {
        cb(NULL, ctx);
        return;
    }

    cJSON *cfg = yt_read_cfg(yt);
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    int signed_in = acc && acc[0];
    cJSON_Delete(cfg);
    if (!signed_in) {
        cb(NULL, ctx);
        return;
    }

    int resting = yt->failed_at && (clock_now_ms() - yt->failed_at < YT_RETRY_MS);
    if (!resting && yt->feed_valid && clock_now_ms() - yt->feed_at > yt_good_for_ms(yt)) {
        start_refresh(yt, NULL, NULL);
    }
    if (!resting && !yt->feed_valid) {
        FeaturedWait *fw = calloc(1, sizeof *fw);
        if (!fw) {
            cb(NULL, ctx);
            return;
        }
        fw->yt = yt;
        fw->cb = cb;
        fw->ctx = ctx;
        fw->next = yt->featured_waits;
        yt->featured_waits = fw;
        fw->timer = loop_timer_add(yt->loop, YT_FIRST_WAIT_MS, 0, on_featured_first_timeout, fw);
        RefreshWaiter *rw = start_refresh(yt, on_featured_refresh_done, fw);
        /* Check if fw is still alive (refresh didn't complete synchronously). */
        for (FeaturedWait *cur = yt->featured_waits; cur; cur = cur->next) {
            if (cur == fw) {
                if (rw) fw->rw = rw;
                else featured_wait_finish(fw);
                return;
            }
        }
        return;
    }

    cb(build_featured_shelf(yt), ctx);
}

static void on_revoke_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    YouTube *yt = ctx;
    if (!yt->destroyed) {
        if (resp->err != HTTP_OK) {
            yt_log(yt, "youtube: signed out (revoke failed: %s)", resp->error);
        } else if (resp->status == 200) {
            yt_log(yt, "youtube: signed out (access revoked)");
        } else {
            yt_log(yt, "youtube: signed out (revoke: %d)", resp->status);
        }
    }
    yt_release(yt);
}

cJSON *youtube_disconnect(YouTube *yt)
{
    if (!yt) return youtube_status(NULL);
    cJSON *cfg = yt_read_cfg(yt);
    const char *ref = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeRefresh"));
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    char *grant = strdup((ref && ref[0]) ? ref : (acc ? acc : ""));

    yt_forget(yt, cfg);
    yt_write_cfg(yt, cfg);
    cJSON_Delete(cfg);

    if (yt->poll_timer) {
        loop_timer_cancel(yt->loop, yt->poll_timer);
        yt->poll_timer = 0;
    }
    pending_free(yt->pending);
    yt->pending = NULL;
    yt->error[0] = '\0';

    if (grant && grant[0]) {
        yt_emit(yt, "featured");
        yt->refs++;
        KV fields[1] = { { "token", grant } };
        if (!yt_oauth_post(yt, "/revoke", fields, 1, on_revoke_done, yt)) {
            yt_release(yt);
        }
    }
    free(grant);
    return youtube_status(yt);
}

static void on_warm_timer(Loop *loop, void *ctx)
{
    (void)loop;
    YouTube *yt = ctx;
    yt->warm_timer = 0;
    if (!yt->destroyed) start_refresh(yt, NULL, NULL);
}

void youtube_start(YouTube *yt)
{
    if (!yt || yt->destroyed) return;
    cJSON *cfg = yt_read_cfg(yt);
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    int signed_in = acc && acc[0];
    cJSON_Delete(cfg);
    if (signed_in) {
        if (yt->warm_timer) loop_timer_cancel(yt->loop, yt->warm_timer);
        yt->warm_timer = loop_timer_add(yt->loop, YT_WARM_MS, 0, on_warm_timer, yt);
    }
}

/* ------------------------------------------------------------------ lifecycle */

YouTube *youtube_new(const YouTubeOpts *opts)
{
    if (!opts || !opts->loop || !opts->work) return NULL;
    YouTube *yt = calloc(1, sizeof *yt);
    if (!yt) return NULL;
    yt->loop = opts->loop;
    yt->work = opts->work;
    yt->read_config = opts->read_config;
    yt->write_config = opts->write_config;
    yt->emit = opts->emit;
    yt->log_cb = opts->log;
    yt->cb_ctx = opts->cb_ctx;
    yt->refs = 1;

    snprintf(yt->oauth_base, sizeof yt->oauth_base, "%s",
             env_str("HOMEPLUS_GOOGLE_OAUTH", "https://oauth2.googleapis.com"));
    snprintf(yt->api_base, sizeof yt->api_base, "%s",
             env_str("HOMEPLUS_YOUTUBE_API", "https://www.googleapis.com/youtube/v3"));
    return yt;
}

void youtube_free(YouTube *yt)
{
    if (!yt || yt->destroyed) return;
    yt->destroyed = 1;

    if (yt->poll_timer) {
        loop_timer_cancel(yt->loop, yt->poll_timer);
        yt->poll_timer = 0;
    }
    if (yt->warm_timer) {
        loop_timer_cancel(yt->loop, yt->warm_timer);
        yt->warm_timer = 0;
    }
    while (yt->featured_waits) {
        featured_wait_finish(yt->featured_waits);
    }
    for (ActiveWork *aw = yt->active_works; aw; aw = aw->next) {
        work_cancel(yt->work, aw->wid);
    }
    yt_release(yt);
}

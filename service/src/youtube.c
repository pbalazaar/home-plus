/* YouTube: new videos from the channels you subscribe to, in YouTube's Top Shelf. */
#include "youtube.h"

#include <ctype.h>
#include <errno.h>
#include <limits.h>
#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_client.h"
#include "js.h"
#include "people.h"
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
#define YT_NO_LIST       "YouTube's answer has no list where one should be"

/* ------------------------------------------------------------------ pure helpers */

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

/* String(v || ''), for what should be a string: the caller frees it. */
static char *js_text(const cJSON *v)
{
    if (!js_yes(v)) return strdup("");
    if (cJSON_IsString(v)) return strdup(v->valuestring);
    if (cJSON_IsTrue(v)) return strdup("true");
    if (cJSON_IsNumber(v)) {
        char buf[32];
        double d = v->valuedouble;
        if (d == floor(d) && fabs(d) < 1e21) {
            snprintf(buf, sizeof buf, "%.0f", d);
        } else {
            int digits = 1;
            do snprintf(buf, sizeof buf, "%.*g", digits, d);
            while (++digits <= 17 && strtod(buf, NULL) != d);
        }
        return strdup(buf);
    }
    return strdup(cJSON_IsObject(v) ? "[object Object]" : "");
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
static int64_t iso_digits(const char **p)
{
    int64_t v = 0;
    while (isdigit((unsigned char)**p)) {
        if (v < 100000000000LL) v = v * 10 + (**p - '0'); /* (far past any video, and no overflow) */
        (*p)++;
    }
    return v;
}

int yt_duration(const char *iso)
{
    if (!iso || iso[0] != 'P') return 0;
    const char *p = iso + 1;
    int64_t days = 0, hours = 0, mins = 0, secs = 0;

    if (isdigit((unsigned char)*p)) {
        days = iso_digits(&p);
        if (*p++ != 'D') return 0;
    }
    if (*p == 'T') {
        p++;
        int64_t *const part[3] = { &hours, &mins, &secs };
        for (int i = 0; i < 3; i++) {
            const char *q = p;
            if (!isdigit((unsigned char)*q)) break;
            int64_t v = iso_digits(&q);
            if (*q != "HMS"[i]) continue;
            *part[i] = v;
            p = q + 1;
        }
    }
    if (*p != '\0') return 0;
    int64_t total = ((days * 24 + hours) * 60 + mins) * 60 + secs;
    return total > INT_MAX ? INT_MAX : (int)total;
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

/* At most max_bytes of UTF-8, cut between characters, ending with "…" (the launcher's buffers are bytes). */
char *yt_fit(const char *text, size_t max_bytes)
{
    char *s = js_trimmed(text);
    if (!s) return strdup("");
    size_t len = strlen(s);
    if (len <= max_bytes) return s;

    const char *ell = "\xE2\x80\xA6"; /* U+2026 */
    size_t ell_len = 3;
    size_t used = ell_len;
    size_t pos = 0;
    while (pos < len) {
        size_t cl = utf8_char_len((const unsigned char *)s + pos, len - pos);
        if (used + cl > max_bytes) break;
        used += cl;
        pos += cl;
    }
    size_t keep = pos;
    keep = js_trim_end(s, keep);

    char *out = malloc(keep + ell_len + 1);
    if (!out) {
        free(s);
        return strdup("");
    }
    memcpy(out, s, keep);
    memcpy(out + keep, ell, ell_len);
    out[keep + ell_len] = '\0';
    free(s);
    return out;
}

static int is_hashtag_line(const char *line)
{
    const char *p = line;
    int words = 0;
    while (*p) {
        size_t w;
        while ((w = js_space(p)) != 0) p += w;
        if (!*p) break;
        if (p[0] != '#' || !p[1] || js_space(p + 1)) return 0;
        words++;
        while (*p && !js_space(p)) p++;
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

char *yt_blurb(const char *description)
{
    if (!description || !description[0]) return strdup("");
    StrBuf out;
    sb_init(&out);
    size_t out_u16 = 0;

    const char *p = description;
    while (*p) {
        const char *nl = strchr(p, '\n');
        char *line = strndup(p, nl ? (size_t)(nl - p) : strlen(p));
        if (!line) break;
        js_trim(line);
        if (line[0] && !contains_ci(line, "http://") && !contains_ci(line, "https://") && !contains_ci(line, "www.") &&
            !is_hashtag_line(line) && !is_chapter_line(line)) {
            size_t units = js_length(line);
            if (out.len > 0 && out_u16 + units > 300) {
                free(line);
                break;
            }
            if (out.len > 0) {
                sb_putc(&out, ' ');
                out_u16 += 1;
            }
            sb_puts(&out, line);
            out_u16 += units;
        }
        free(line);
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

/* application/x-www-form-urlencoded, as URLSearchParams writes it: a space is "+", and only letters, digits
 * and *-._ stay as they are. */
static void form_put(StrBuf *sb, const char *s)
{
    for (; *s; s++) {
        unsigned char c = (unsigned char)*s;
        if (isalnum(c) || strchr("*-._", c)) sb_putc(sb, (char)c);
        else if (c == ' ') sb_putc(sb, '+');
        else sb_printf(sb, "%%%02X", c);
    }
}

static char *encode_form(const KV *pairs, size_t n)
{
    StrBuf sb;
    sb_init(&sb);
    for (size_t i = 0; i < n; i++) {
        if (!pairs[i].k || !pairs[i].v) continue;
        if (sb.len > 0) sb_putc(&sb, '&');
        form_put(&sb, pairs[i].k);
        sb_putc(&sb, '=');
        form_put(&sb, pairs[i].v);
    }
    return sb_take(&sb);
}

/* ------------------------------------------------------------------ YouTube struct & state */

/* a code on show */
typedef struct {
    uint64_t gen; /* which one: a poll's answer counts only for the code it asked about */
    char *code;
    char *url;
    char *device;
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

/* a featured() waiting for the first list */
typedef struct FeaturedWait {
    YouTube *yt;
    YouTubeJsonCb cb;
    void *ctx;
    LoopTimerId timer;
    struct FeaturedWait *next;
} FeaturedWait;

/* The list of someone who isn't in use now */
typedef struct Away {
    struct Away *next;
    char id[16];
    int64_t subs_at, feed_at;
    char **subs_ids;
    size_t subs_count, feed_count;
    YtVideo *feed_videos;
    int feed_valid, feed_cost;
} Away;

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
    uint64_t codes; /* issued so far */
    LoopTimerId poll_timer;
    LoopTimerId warm_timer;
    char *error; /* what the sign-in ran into, or NULL */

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
    Away *away;

    FeedJob *fetching;
    int answered; /* by Google, since that began */
    int64_t failed_at;

    FeaturedWait *featured_waits;
    ActiveWork *active_works;

    int refs;
    int destroyed;
};

static void yt_log(YouTube *yt, const char *fmt, ...) __attribute__((format(printf, 2, 3)));
static void yt_log(YouTube *yt, const char *fmt, ...)
{
    va_list ap, again;
    va_start(ap, fmt);
    va_copy(again, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    char *line = n >= 0 ? malloc((size_t)n + 1) : NULL;
    if (line) vsnprintf(line, (size_t)n + 1, fmt, again);
    va_end(again);
    if (!line) return;
    if (yt && yt->log_cb) yt->log_cb(line, yt->cb_ctx);
    else log_msg("%s", line);
    free(line);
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

/* cfg[key] = item: in its place if it's there, else at the end. */
static void cfg_set(cJSON *cfg, const char *key, cJSON *item)
{
    if (!item) return;
    if (cJSON_GetObjectItemCaseSensitive(cfg, key)) cJSON_ReplaceItemInObjectCaseSensitive(cfg, key, item);
    else cJSON_AddItemToObject(cfg, key, item);
}

static void yt_set_error(YouTube *yt, const char *text)
{
    free(yt->error);
    yt->error = text && text[0] ? strdup(text) : NULL;
}

static void pending_free(PendingAuth *p)
{
    if (!p) return;
    free(p->code);
    free(p->url);
    free(p->device);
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

/* Signing out: the sign-in goes from the settings, and once they're written, what came with it from here */
static void yt_drop_tokens(cJSON *cfg)
{
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeAccess");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeRefresh");
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "youtubeExpires");
}

static void yt_signed_out(YouTube *yt)
{
    yt->sign_in++;
    subs_clear(yt);
    feed_clear(yt);
}

static void away_free(Away *a)
{
    for (size_t i = 0; i < a->subs_count; i++) free(a->subs_ids[i]);
    free(a->subs_ids);
    videos_free(a->feed_videos, a->feed_count);
    free(a);
}

static Away *away_take(YouTube *yt, const char *id)
{
    for (Away **p = &yt->away; *p; p = &(*p)->next) {
        Away *a = *p;
        if (strcmp(a->id, id)) continue;
        *p = a->next;
        return a;
    }
    return NULL;
}

static void away_clear(YouTube *yt)
{
    while (yt->away) {
        Away *a = yt->away;
        yt->away = a->next;
        away_free(a);
    }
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
    away_clear(yt);
    free(yt->error);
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
    if (resp->status) yt->answered = 1;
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
    double exp_s = js_number(cJSON_GetObjectItemCaseSensitive(t, "expires_in"));
    if (isnan(exp_s) || exp_s == 0) exp_s = 3600;
    const cJSON *renewal = cJSON_GetObjectItemCaseSensitive(t, "refresh_token");

    cJSON *cfg = yt_read_cfg(yt);
    char *access = js_text(cJSON_GetObjectItemCaseSensitive(t, "access_token"));
    cfg_set(cfg, "youtubeAccess", cJSON_CreateString(access ? access : ""));
    free(access);
    if (js_yes(renewal)) {
        char *refresh = js_text(renewal);
        cfg_set(cfg, "youtubeRefresh", cJSON_CreateString(refresh ? refresh : ""));
        free(refresh);
    }
    cfg_set(cfg, "youtubeExpires", cJSON_CreateNumber((double)clock_now_ms() + exp_s * 1000.0));
    int rc = yt_write_cfg(yt, cfg);
    cJSON_Delete(cfg);
    return rc;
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

/* Google ended the sign-in, so there's no new token: signed out here too. When config.json can't be written it's still
 * signed in, and only whoever asked is told: the launcher, told as well, would ask for the Top Shelf again, which
 * would have the sign-in renewed again, and so on. */
static void ended_by_google(YouTube *yt, const char *why)
{
    cJSON *cfg = yt_read_cfg(yt);
    yt_drop_tokens(cfg);
    int rc = yt_write_cfg(yt, cfg);
    cJSON_Delete(cfg);
    if (rc != 0) {
        renew_finish(yt, NULL, 0, CONFIG_NOT_WRITTEN);
        return;
    }
    yt_signed_out(yt);
    yt_set_error(yt, tr("Google ended the YouTube sign-in. Sign in again in Settings \xE2\x86\x92 Accounts"));
    yt_log(yt, "youtube: signed out by Google: %s", why);
    yt_emit(yt, "featured");
    renew_finish(yt, NULL, 401, "YouTube isn\xE2\x80\x99t signed in");
}

typedef struct {
    YouTube *yt;
    uint64_t was_sign_in;
    unsigned turn; /* whose sign-in it is (people_turn) */
} RenewCtx;

static void on_renew_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    RenewCtx *rc = ctx;
    YouTube *yt = rc->yt;
    uint64_t was = rc->was_sign_in;
    int theirs = rc->turn != people_turn();
    free(rc);
    if (theirs && !yt->destroyed) { /* someone else is in use: whoever waited has heard (youtube_switched). Google renews it again */
        yt_release(yt);
        return;
    }

    if (yt->destroyed) {
        renew_finish(yt, NULL, 401, "destroyed");
        yt_release(yt);
        return;
    }
    if (resp->err != HTTP_OK) {
        renew_finish(yt, NULL, 0, resp->error[0] ? resp->error : "request failed");
        yt_release(yt);
        return;
    }
    if (yt->sign_in != was) { /* signed out, or another client set, while Google answered: not kept */
        renew_finish(yt, NULL, 401, "YouTube isn\xE2\x80\x99t signed in");
        yt_release(yt);
        return;
    }

    const cJSON *j = resp->json;
    const cJSON *at = cJSON_GetObjectItemCaseSensitive(j, "access_token");
    if (resp->status == 200 && js_yes(at)) {
        char *tok = js_text(at);
        if (yt_save_tokens(yt, j) < 0) renew_finish(yt, NULL, 0, CONFIG_NOT_WRITTEN);
        else renew_finish(yt, tok, 200, NULL);
        free(tok);
        yt_release(yt);
        return;
    }

    const cJSON *e = cJSON_GetObjectItemCaseSensitive(j, "error");
    const char *jerr = cJSON_GetStringValue(e);
    if (jerr && (strcmp(jerr, "invalid_grant") == 0 ||
                 strcmp(jerr, "invalid_client") == 0 ||
                 strcmp(jerr, "unauthorized_client") == 0)) {
        ended_by_google(yt, jerr);
        yt_release(yt);
        return;
    }

    /* No status: it isn't a list's 404, which would have the channel passed over. */
    char *why = js_text(e);
    char *msg = lang_fmt_dup("Google didn\xE2\x80\x99t renew the sign-in (%d %s)", resp->status, why ? why : "");
    renew_finish(yt, NULL, 0, msg ? msg : "renewal failed");
    free(msg);
    free(why);
    yt_release(yt);
}

static void get_token(YouTube *yt, void (*cb)(const char *tok, int status, const char *err, void *ctx), void *ctx)
{
    cJSON *cfg = yt_read_cfg(yt);
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    const char *ref = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeRefresh"));
    const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientId"));
    const char *sec = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientSecret"));
    double exp = js_number(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeExpires"));
    if (isnan(exp)) exp = 0;

    if (!acc || !acc[0]) {
        cJSON_Delete(cfg);
        cb(NULL, 401, "YouTube isn\xE2\x80\x99t signed in", ctx);
        return;
    }
    if ((double)clock_now_ms() < exp - 5.0 * 60 * 1000) {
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
    rc->turn = people_turn();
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
    unsigned turn; /* whose list it's for (people_turn): it's never asked for with another's sign-in */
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
    void (*cb)(cJSON *, int, const char *, const char *, void *) = ar->cb;
    void *uctx = ar->ctx;

    if (yt->destroyed) {
        api_req_free(ar);
        if (cb) cb(NULL, 0, "", "destroyed", uctx);
        yt_release(yt);
        return;
    }

    if (resp->err == HTTP_OK && resp->status == 200 && js_yes(resp->json)) {
        cJSON *json = resp->json;
        resp->json = NULL;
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
            cfg_set(cfg, "youtubeExpires", cJSON_CreateNumber(0));
            (void)yt_write_cfg(yt, cfg); /* (unwritten, the second answer of 401 is the caller's) */
        }
        cJSON_Delete(cfg);
        ar->again = 1;
        free(ar->used_token);
        ar->used_token = NULL;
        api_req_start(ar);
        return;
    }

    char *reason = NULL, *msg = NULL;
    int status = 0;
    if (resp->err != HTTP_OK) {
        msg = strdup(resp->error[0] ? resp->error : "request failed");
    } else {
        status = resp->status;
        const cJSON *e = cJSON_GetObjectItemCaseSensitive(resp->json, "error");
        const cJSON *errs = cJSON_GetObjectItemCaseSensitive(e, "errors");
        const cJSON *e0 = cJSON_IsArray(errs) ? cJSON_GetArrayItem(errs, 0) : NULL;
        reason = js_text(cJSON_GetObjectItemCaseSensitive(e0, "reason"));
        msg = lang_fmt_dup("YouTube %s: %d%s%s", ar->name, status, reason && reason[0] ? " " : "",
                           reason ? reason : "");
    }

    api_req_free(ar);
    if (cb) cb(NULL, status, reason ? reason : "", msg ? msg : "failed", uctx);
    free(reason);
    free(msg);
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
    if (ar->turn != people_turn()) {
        on_api_token(NULL, 0, "someone else is in use", ar);
        return;
    }
    get_token(ar->yt, on_api_token, ar);
}

static void yt_api_call(YouTube *yt, unsigned turn, const char *name, const KV *params, size_t nparams,
                        void (*cb)(cJSON *json, int status, const char *reason, const char *err, void *ctx),
                        void *ctx)
{
    ApiReq *ar = calloc(1, sizeof *ar);
    if (!ar) {
        cb(NULL, 0, "", "out of memory", ctx);
        return;
    }
    ar->yt = yt;
    ar->turn = turn;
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
    size_t chan; /* which subscription it came from */
} CandVideo;

struct FeedJob {
    YouTube *yt;
    uint64_t was_sign_in;
    unsigned turn; /* people_turn */
    int cost;

    /* subscriptions stage */
    char **chan_ids;
    size_t chan_count;
    size_t chan_cap;
    char *next_page;

    /* channelVideos stage (up to YT_PARALLEL concurrent workers) */
    size_t next_chan;
    size_t active_chans;
    int pumping;
    int failed;
    char *err_msg;

    /* collected candidate videos */
    CandVideo *cands;
    size_t cand_count;
    size_t cand_cap;
};

static void featured_waits_answer(YouTube *yt);

static void feed_job_free(FeedJob *fj)
{
    if (!fj) return;
    for (size_t i = 0; i < fj->chan_count; i++) free(fj->chan_ids[i]);
    free(fj->chan_ids);
    free(fj->next_page);
    free(fj->err_msg);
    free(fj->cands);
    free(fj);
}

static void feed_job_fail(FeedJob *fj, const char *why)
{
    if (fj->failed) return;
    fj->failed = 1;
    fj->err_msg = strdup(why);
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

/* The end of a fetch: the list is kept (the job owns videos until then), or the old one stays. err_msg may
 * be the job's own, so the job goes last. */
static void refresh_complete(FeedJob *fj, YtVideo *videos, size_t nvideos, int ok, const char *err_msg)
{
    YouTube *yt = fj->yt;

    if (yt->fetching == fj) yt->fetching = NULL;
    if (yt->destroyed || fj->turn != people_turn()) { /* (someone else is in use: nobody waits for this one) */
        videos_free(videos, nvideos);
        feed_job_free(fj);
        yt_release(yt);
        return;
    }

    if (ok && yt->sign_in == fj->was_sign_in) {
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
        yt->feed_cost = fj->cost;
        yt->failed_at = 0;
        yt_log(yt, "youtube: %zu videos from %zu channels (%d units)", nvideos, fj->chan_count, fj->cost);
        if (changed) yt_emit(yt, "featured");
    } else {
        videos_free(videos, nvideos);
        if (yt->answered) yt->failed_at = clock_now_ms(); /* (nobody there, the network's not up yet: that cost no units) */
        yt_log(yt, "youtube: list not updated: %s",
               ok ? "YouTube isn\xE2\x80\x99t signed in" : err_msg && err_msg[0] ? err_msg : "failed");
    }

    feed_job_free(fj);
    featured_waits_answer(yt);
    yt_release(yt); /* balances the job's ref */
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
    if (js_yes(items) && !cJSON_IsArray(items)) {
        cJSON_Delete(json);
        refresh_complete(fj, NULL, 0, 0, YT_NO_LIST);
        return;
    }

    YtVideo *out = calloc(YT_MAX_ITEMS, sizeof *out);
    if (!out) {
        cJSON_Delete(json);
        refresh_complete(fj, NULL, 0, 0, "out of memory");
        return;
    }
    size_t nout = 0;
    size_t top = fj->cand_count < 50 ? fj->cand_count : 50;

    for (size_t i = 0; i < top && nout < YT_MAX_ITEMS; i++) {
        const CandVideo *c = &fj->cands[i];
        const cJSON *found = NULL;
        for (const cJSON *v = items ? items->child : NULL; v; v = v->next) {
            const char *vid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(v, "id"));
            if (vid && strcmp(vid, c->id) == 0) found = v; /* (listed twice: the last one) */
        }
        const cJSON *sn = cJSON_GetObjectItemCaseSensitive(found, "snippet");
        const cJSON *cd = cJSON_GetObjectItemCaseSensitive(found, "contentDetails");
        const char *lbc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sn, "liveBroadcastContent"));
        if (!js_yes(cd) || !lbc || strcmp(lbc, "none") != 0) continue; /* (gone, live or upcoming) */

        int seconds = yt_duration(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cd, "duration")));
        if (seconds <= (c->is_long ? YT_SHORT_S : YT_MAYBE_SHORT_S)) continue;

        snprintf(out[nout].id, sizeof out[nout].id, "%s", c->id);
        out[nout].title = js_text(cJSON_GetObjectItemCaseSensitive(sn, "title"));
        out[nout].channel = js_text(cJSON_GetObjectItemCaseSensitive(sn, "channelTitle"));
        out[nout].description = js_text(cJSON_GetObjectItemCaseSensitive(sn, "description"));
        out[nout].seconds = seconds;
        out[nout].at = c->at;
        out[nout].picture = strdup(best_https_thumbnail(cJSON_GetObjectItemCaseSensitive(sn, "thumbnails")));
        nout++;
    }

    cJSON_Delete(json);
    refresh_complete(fj, out, nout, 1, NULL);
}

static int cmp_cand_chan(const void *pa, const void *pb)
{
    const CandVideo *a = pa, *b = pb;
    return a->chan < b->chan ? -1 : a->chan > b->chan ? 1 : 0;
}

static int cmp_cand_at_desc(const void *pa, const void *pb)
{
    const CandVideo *a = pa, *b = pb;
    if (b->at != a->at) return b->at > a->at ? 1 : -1;
    return 0;
}

static void start_videos_stage(FeedJob *fj)
{
    /* The channels' lists arrived in any order: they're taken in the subscriptions', so a video listed twice
     * counts where it's listed first, and videos of the same moment stay in that order. */
    if (fj->cand_count > 1) stable_sort(fj->cands, fj->cand_count, sizeof *fj->cands, cmp_cand_chan);
    size_t kept = 0;
    for (size_t i = 0; i < fj->cand_count; i++) {
        size_t j = 0;
        while (j < kept && strcmp(fj->cands[j].id, fj->cands[i].id) != 0) j++;
        if (j == kept) fj->cands[kept++] = fj->cands[i];
    }
    fj->cand_count = kept;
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
    yt_api_call(fj->yt, fj->turn, "videos", params, 3, on_videos_done, fj);
    sb_free(&ids);
}

static void add_candidate(FeedJob *fj, const char *vid, int64_t at, int is_long, size_t chan)
{
    if (fj->cand_count == fj->cand_cap) {
        size_t nc = fj->cand_cap ? fj->cand_cap * 2 : 64;
        CandVideo *arr = realloc(fj->cands, nc * sizeof *arr);
        if (!arr) return;
        fj->cands = arr;
        fj->cand_cap = nc;
    }
    CandVideo *c = &fj->cands[fj->cand_count++];
    snprintf(c->id, sizeof c->id, "%s", vid);
    c->at = at;
    c->is_long = is_long;
    c->chan = chan;
}

typedef struct {
    FeedJob *fj;
    size_t chan; /* in fj->chan_ids */
    int attempt; /* 0 = UULF (long), 1 = UU (all uploads) */
} ChanReq;

static void pump_channels(FeedJob *fj);
static void on_chan_playlist_done(cJSON *json, int status, const char *reason, const char *err, void *ctx);

/* The channel's long-form list (UULF...), or all its uploads (UU...). May answer at once. */
static void ask_playlist(ChanReq *cr)
{
    FeedJob *fj = cr->fj;
    char pl[32];
    snprintf(pl, sizeof pl, "%s%s", cr->attempt ? "UU" : "UULF", fj->chan_ids[cr->chan] + 2);
    fj->cost++;
    KV params[3] = {
        { "part", "contentDetails" },
        { "playlistId", pl },
        { "maxResults", "3" }
    };
    yt_api_call(fj->yt, fj->turn, "playlistItems", params, 3, on_chan_playlist_done, cr);
}

static void chan_done(ChanReq *cr)
{
    FeedJob *fj = cr->fj;
    free(cr);
    fj->active_chans--;
    pump_channels(fj);
}

static void on_chan_playlist_done(cJSON *json, int status, const char *reason, const char *err, void *ctx)
{
    ChanReq *cr = ctx;
    FeedJob *fj = cr->fj;

    if (fj->yt->destroyed) {
        if (json) cJSON_Delete(json);
        chan_done(cr);
        return;
    }

    if (json) {
        const cJSON *items = cJSON_GetObjectItemCaseSensitive(json, "items");
        if (js_yes(items) && !cJSON_IsArray(items)) {
            feed_job_fail(fj, YT_NO_LIST);
        } else {
            for (const cJSON *it = items ? items->child : NULL; it; it = it->next) {
                const cJSON *cd = cJSON_GetObjectItemCaseSensitive(it, "contentDetails");
                const char *vid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cd, "videoId"));
                const char *pub = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cd, "videoPublishedAt"));
                int64_t at = parse_iso8601_ms(pub);
                if (is_valid_video_id(vid) && at > 0) add_candidate(fj, vid, at, cr->attempt == 0, cr->chan);
            }
        }
        cJSON_Delete(json);
        chan_done(cr);
        return;
    }

    int skippable = (status == 404) ||
                    (reason && (strcmp(reason, "playlistItemsNotAccessible") == 0 ||
                                strcmp(reason, "playlistOperationUnsupported") == 0));
    if (skippable && cr->attempt == 0) {
        cr->attempt = 1;
        ask_playlist(cr);
        return;
    }
    if (!skippable) feed_job_fail(fj, err ? err : "playlistItems failed");
    chan_done(cr);
}

static void pump_channels(FeedJob *fj)
{
    if (fj->pumping) return; /* a list answered at once: the loop below goes on */
    fj->pumping = 1;
    while (!fj->failed && !fj->yt->destroyed &&
           fj->active_chans < YT_PARALLEL && fj->next_chan < fj->chan_count) {
        ChanReq *cr = calloc(1, sizeof *cr);
        if (!cr) {
            feed_job_fail(fj, "out of memory");
            break;
        }
        cr->fj = fj;
        cr->chan = fj->next_chan++;
        fj->active_chans++;
        ask_playlist(cr);
    }
    fj->pumping = 0;

    if (fj->active_chans > 0) return;
    if (fj->failed || fj->yt->destroyed) refresh_complete(fj, NULL, 0, 0, fj->err_msg);
    else start_videos_stage(fj);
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
    if (js_yes(items) && !cJSON_IsArray(items) && !cJSON_IsString(items)) {
        cJSON_Delete(json);
        refresh_complete(fj, NULL, 0, 0, YT_NO_LIST);
        return;
    }
    for (const cJSON *s = items ? items->child : NULL; s; s = s->next) {
        const cJSON *sn = cJSON_GetObjectItemCaseSensitive(s, "snippet");
        const cJSON *rid = cJSON_GetObjectItemCaseSensitive(sn, "resourceId");
        const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(rid, "channelId"));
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

    const char *np = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(json, "nextPageToken"));
    free(fj->next_page);
    fj->next_page = np && np[0] ? strdup(np) : NULL;
    cJSON_Delete(json);

    if (fj->next_page && fj->chan_count < YT_MAX_CHANNELS) {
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
    if (fj->next_page) params[n++] = (KV){ "pageToken", fj->next_page };
    yt_api_call(fj->yt, fj->turn, "subscriptions", params, n, on_subs_page_done, fj);
}

/* The list again (once at a time); a fetch that can't even be asked for ends before this returns. */
static void start_refresh(YouTube *yt)
{
    if (yt->fetching) return;

    FeedJob *fj = calloc(1, sizeof *fj);
    if (!fj) return;
    fj->yt = yt;
    fj->was_sign_in = yt->sign_in;
    fj->turn = people_turn();
    yt->fetching = fj;
    yt->answered = 0;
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
}

/* ------------------------------------------------------------------ Device OAuth polling */

static void schedule_poll(YouTube *yt);

typedef struct {
    YouTube *yt;
    uint64_t gen; /* the code asked about */
} PollCtx;

static void on_poll_http(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    PollCtx *pc = ctx;
    YouTube *yt = pc->yt;
    uint64_t gen = pc->gen;
    free(pc);

    PendingAuth *p = yt->pending;
    if (yt->destroyed || !p || p->gen != gen) { /* (another sign-in since) */
        yt_release(yt);
        return;
    }

    if (resp->err != HTTP_OK) {
        yt_log(yt, "youtube: poll error %s", resp->error[0] ? resp->error : "request failed");
        schedule_poll(yt);
        yt_release(yt);
        return;
    }

    const cJSON *j = resp->json;
    if (resp->status == 200 && js_yes(cJSON_GetObjectItemCaseSensitive(j, "access_token"))) {
        int saved = yt_save_tokens(yt, j);
        if (saved < 0) {
            yt_log(yt, "youtube: save tokens error %s", CONFIG_NOT_WRITTEN);
            yt_set_error(yt, CONFIG_NOT_WRITTEN);
        }
        pending_free(yt->pending);
        yt->pending = NULL;
        if (saved >= 0) {
            yt_log(yt, "youtube: connected");
            start_refresh(yt); /* its Top Shelf, now */
        }
        yt_release(yt);
        return;
    }

    const cJSON *e = cJSON_GetObjectItemCaseSensitive(j, "error");
    const char *jerr = cJSON_GetStringValue(e);
    if (jerr && strcmp(jerr, "slow_down") == 0) {
        p->interval_s += 5.0;
    } else if (!jerr || strcmp(jerr, "authorization_pending") != 0) {
        /* turned down, expired, or the secret is wrong */
        pending_free(yt->pending);
        yt->pending = NULL;
        char *why = js_text(e);
        if (jerr && strcmp(jerr, "access_denied") == 0) {
            yt_set_error(yt, tr("You said no on your phone, so YouTube isn\xE2\x80\x99t connected"));
        } else if (jerr && strcmp(jerr, "invalid_client") == 0) {
            yt_set_error(yt, tr("Google didn\xE2\x80\x99t take the client\xE2\x80\x99s secret. Paste it again on the keys page"));
        } else if (jerr && (strcmp(jerr, "expired_token") == 0 || strcmp(jerr, "invalid_grant") == 0)) {
            yt_set_error(yt, NULL);
        } else {
            char stbuf[16];
            snprintf(stbuf, sizeof stbuf, "%d", resp->status);
            char *msg = lang_fmt_dup(tr("Google stopped the sign-in (%s)"), why && why[0] ? why : stbuf);
            yt_set_error(yt, msg);
            free(msg);
        }
        yt_log(yt, "youtube: sign-in ended: %d %s", resp->status, why ? why : "");
        free(why);
        yt_release(yt);
        return;
    }

    schedule_poll(yt);
    yt_release(yt);
}

static void on_poll_timer(Loop *loop, void *ctx)
{
    (void)loop;
    YouTube *yt = ctx;
    yt->poll_timer = 0;
    PendingAuth *p = yt->pending;
    if (yt->destroyed || !p) return;

    if (clock_now_ms() > p->expires_at) {
        pending_free(yt->pending);
        yt->pending = NULL;
        return;
    }

    PollCtx *pc = calloc(1, sizeof *pc);
    if (pc) {
        pc->yt = yt;
        pc->gen = p->gen;
        yt->refs++;
        KV fields[4] = {
            { "client_id", p->client_id },
            { "client_secret", p->secret },
            { "device_code", p->device },
            { "grant_type", "urn:ietf:params:oauth:grant-type:device_code" }
        };
        if (yt_oauth_post(yt, "/token", fields, 4, on_poll_http, pc)) return;
        free(pc);
        yt_release(yt);
    }
    yt_log(yt, "youtube: poll error %s", "request failed");
    schedule_poll(yt);
}

static void schedule_poll(YouTube *yt)
{
    if (yt->poll_timer) loop_timer_cancel(yt->loop, yt->poll_timer);
    double ms = ceil(yt->pending->interval_s * 1000.0);
    if (!(ms >= 1 && ms <= INT_MAX)) ms = 1; /* as setTimeout has it */
    yt->poll_timer = loop_timer_add(yt->loop, (int)ms, 0, on_poll_timer, yt);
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
    cJSON_AddStringToObject(o, "error", yt->error ? yt->error : "");
    cJSON_Delete(cfg);
    return o;
}

cJSON *youtube_setup(YouTube *yt, const char *client_id, const char *secret,
                     LangProblem **out_err)
{
    if (out_err) *out_err = NULL;
    if (!yt) return NULL;
    char *id = js_trimmed(client_id);
    char *sec = js_trimmed(secret);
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
    int another = !old_id || strcmp(old_id, id) != 0; /* (one's sign-in is no good with the other) */
    if (another) {
        yt_drop_tokens(cfg);
        people_put_away(cfg, yt_drop_tokens);
    }

    cfg_set(cfg, "youtubeClientId", cJSON_CreateString(id));
    cfg_set(cfg, "youtubeClientSecret", cJSON_CreateString(sec));
    int rc = yt_write_cfg(yt, cfg);

    const char *now_acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    int now = now_acc && now_acc[0];
    cJSON_Delete(cfg);
    free(id);
    free(sec);
    if (rc != 0) {
        if (out_err) *out_err = problem_raw(CONFIG_NOT_WRITTEN);
        return NULL;
    }
    if (another) {
        yt_signed_out(yt);
        away_clear(yt);
    }

    yt_set_error(yt, NULL);
    if (was && !now) yt_emit(yt, "featured");
    return youtube_status(yt);
}

/* why Google wouldn't start a sign-in, in words for the TV (the caller frees them) */
static char *refusal(const HttpJsonResp *resp)
{
    const cJSON *item = cJSON_GetObjectItemCaseSensitive(resp->json, "error");
    if (!js_yes(item)) item = cJSON_GetObjectItemCaseSensitive(resp->json, "error_code");
    const char *why = cJSON_GetStringValue(item);
    if (!why) why = "";

    if (strcmp(why, "invalid_client") == 0) {
        return strdup(tr("Google doesn\xE2\x80\x99t know that client. It must be a \xE2\x80\x9CTVs and Limited Input devices\xE2\x80\x9D client"));
    }
    if (strcmp(why, "rate_limit_exceeded") == 0) {
        return strdup(tr("Google has had too many sign-ins from this client. Try again later"));
    }
    if (strcmp(why, "invalid_scope") == 0 || strcmp(why, "unauthorized_client") == 0) {
        return strdup(tr("That client can\xE2\x80\x99t sign in on a TV. Make it a \xE2\x80\x9CTVs and Limited Input devices\xE2\x80\x9D client"));
    }
    char *text = js_text(item);
    char stbuf[16];
    snprintf(stbuf, sizeof stbuf, "%d", resp->status);
    char *msg = lang_fmt_dup(tr("Google didn\xE2\x80\x99t start the sign-in (%s)"), text && text[0] ? text : stbuf);
    free(text);
    return msg;
}

typedef struct {
    YouTube *yt;
    char *client_id;
    char *secret;
    unsigned turn; /* who's in use (people_turn) */
    YouTubeJsonCb cb;
    void *ctx;
} StartDeviceCtx;

static void start_device_free(StartDeviceCtx *sd)
{
    free(sd->client_id);
    free(sd->secret);
    free(sd);
}

static void unreachable(YouTube *yt, const char *why)
{
    char *msg = lang_fmt_dup(tr("Couldn\xE2\x80\x99t reach Google: %s"), why);
    yt_set_error(yt, msg);
    free(msg);
    yt_log(yt, "youtube: Couldn\xE2\x80\x99t reach Google: %s", why);
}

static void on_device_code_done(Loop *loop, HttpJsonResp *resp, void *ctx)
{
    (void)loop;
    StartDeviceCtx *sd = ctx;
    YouTube *yt = sd->yt;
    YouTubeJsonCb cb = sd->cb;
    void *uctx = sd->ctx;

    if (yt->destroyed) {
        start_device_free(sd);
        yt_release(yt);
        return;
    }

    if (sd->turn != people_turn()) { /* a code for someone who isn't in use any more */
        start_device_free(sd);
        if (cb) cb(youtube_status(yt), uctx);
        yt_release(yt);
        return;
    }

    if (resp->err != HTTP_OK) {
        unreachable(yt, resp->error[0] ? resp->error : "request failed");
        start_device_free(sd);
        if (cb) cb(youtube_status(yt), uctx);
        yt_release(yt);
        return;
    }

    const cJSON *d = resp->json;
    const cJSON *dc = cJSON_GetObjectItemCaseSensitive(d, "device_code");
    const cJSON *uc = cJSON_GetObjectItemCaseSensitive(d, "user_code");

    if (resp->status != 200 || !js_yes(dc) || !js_yes(uc)) {
        char *msg = refusal(resp);
        yt_set_error(yt, msg);
        free(msg);
        const cJSON *item = cJSON_GetObjectItemCaseSensitive(d, "error");
        if (!js_yes(item)) item = cJSON_GetObjectItemCaseSensitive(d, "error_code");
        char *why = js_text(item);
        yt_log(yt, "youtube: no code: %d %s", resp->status, why ? why : "");
        free(why);
        start_device_free(sd);
        if (cb) cb(youtube_status(yt), uctx);
        yt_release(yt);
        return;
    }

    char *given = js_text(cJSON_GetObjectItemCaseSensitive(d, "verification_url"));
    const char *url = given && given[0] ? given : "https://www.google.com/device";
    if (strncmp(url, "https://", 8) == 0 || strncmp(url, "http://", 7) == 0) { /* /^https?:\/\/(www\.)?/ */
        url += url[4] == 's' ? 8 : 7;
        if (strncmp(url, "www.", 4) == 0) url += 4;
    }

    double exp_s = js_number(cJSON_GetObjectItemCaseSensitive(d, "expires_in"));
    if (isnan(exp_s) || exp_s == 0) exp_s = 1800;
    double interval_s = js_number(cJSON_GetObjectItemCaseSensitive(d, "interval"));
    if (!(interval_s > 0)) interval_s = 5;

    PendingAuth *p = calloc(1, sizeof *p);
    if (p) {
        p->gen = ++yt->codes;
        p->code = js_text(uc);
        p->url = strdup(url);
        p->device = js_text(dc);
        p->expires_at = clock_now_ms() + js_to_int64(exp_s * 1000.0);
        p->interval_s = interval_s;
        p->client_id = sd->client_id;
        p->secret = sd->secret;
        sd->client_id = sd->secret = NULL;
    }
    free(given);
    start_device_free(sd);

    if (yt->poll_timer) {
        loop_timer_cancel(yt->loop, yt->poll_timer);
        yt->poll_timer = 0;
    }
    pending_free(yt->pending);
    yt->pending = p;
    if (p) {
        yt_log(yt, "youtube: sign-in code issued");
        schedule_poll(yt);
    }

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
    yt_set_error(yt, NULL);

    cJSON *cfg = yt_read_cfg(yt);
    const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientId"));
    const char *sec = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeClientSecret"));
    if (!cid || !cid[0] || !sec || !sec[0]) {
        cJSON_Delete(cfg);
        yt_set_error(yt, tr("YouTube isn\xE2\x80\x99t set up: add its client on the keys page first"));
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
    sd->turn = people_turn();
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
        start_device_free(sd);
        unreachable(yt, "request failed");
        cb(youtube_status(yt), ctx);
        yt_release(yt);
    }
}

static int64_t yt_good_for_ms(const YouTube *yt)
{
    int64_t cost = yt->feed_cost; /* (one client has one day's units, for everyone's lists) */
    for (const Away *a = yt->away; a; a = a->next) cost += a->feed_cost;
    int64_t quota = (cost * YT_DAY_MS + YT_DAILY_UNITS - 1) / YT_DAILY_UNITS;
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
    YouTube *yt = fw->yt;
    featured_wait_unlink(yt, fw);
    if (fw->timer) loop_timer_cancel(yt->loop, fw->timer);
    YouTubeJsonCb cb = fw->cb;
    void *ctx = fw->ctx;
    free(fw);
    if (!yt->destroyed && cb) cb(build_featured_shelf(yt), ctx);
}

/* A list is in, or couldn't be fetched: everyone waiting gets what there is. */
static void featured_waits_answer(YouTube *yt)
{
    FeaturedWait *w = yt->featured_waits;
    yt->featured_waits = NULL; /* (a callback may ask again, and wait for the next one) */
    while (w) {
        FeaturedWait *next = w->next;
        w->next = NULL;
        featured_wait_finish(w);
        w = next;
    }
}

static void on_featured_first_timeout(Loop *loop, void *ctx)
{
    (void)loop;
    FeaturedWait *fw = ctx;
    fw->timer = 0;
    featured_wait_finish(fw);
}

int youtube_expected(YouTube *yt, const char *app_id)
{
    if (!yt || yt->destroyed || yt->feed_valid || !app_id || strcmp(app_id, YT_APP)) return 0;
    cJSON *cfg = yt_read_cfg(yt);
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    int signed_in = acc && acc[0];
    cJSON_Delete(cfg);
    return signed_in;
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
        start_refresh(yt); /* this one now, the new one next */
    } else if (!resting && !yt->feed_valid) {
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
        start_refresh(yt); /* answers fw when the list is in: at once, if it can't be asked for */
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

cJSON *youtube_disconnect(YouTube *yt, LangProblem **err)
{
    if (!yt) return youtube_status(NULL);
    cJSON *cfg = yt_read_cfg(yt);
    const char *ref = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeRefresh"));
    const char *acc = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cfg, "youtubeAccess"));
    char *grant = strdup((ref && ref[0]) ? ref : (acc ? acc : ""));

    yt_drop_tokens(cfg);
    int rc = yt_write_cfg(yt, cfg);
    cJSON_Delete(cfg);
    if (rc != 0) {
        free(grant);
        *err = problem_raw(CONFIG_NOT_WRITTEN);
        return NULL;
    }
    yt_signed_out(yt);

    if (yt->poll_timer) {
        loop_timer_cancel(yt->loop, yt->poll_timer);
        yt->poll_timer = 0;
    }
    pending_free(yt->pending);
    yt->pending = NULL;
    yt_set_error(yt, NULL);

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

void youtube_switched(YouTube *yt, const char *was, const char *now)
{
    if (!yt || yt->destroyed) return;
    if (yt->warm_timer) {
        loop_timer_cancel(yt->loop, yt->warm_timer);
        yt->warm_timer = 0;
    }
    if (yt->poll_timer) {
        loop_timer_cancel(yt->loop, yt->poll_timer);
        yt->poll_timer = 0;
    }
    pending_free(yt->pending);
    yt->pending = NULL;
    yt_set_error(yt, NULL);

    Away *a = yt->feed_valid || yt->subs_at ? calloc(1, sizeof *a) : NULL;
    if (a) {
        snprintf(a->id, sizeof a->id, "%s", was);
        a->subs_at = yt->subs_at, a->subs_ids = yt->subs_ids, a->subs_count = yt->subs_count;
        a->feed_at = yt->feed_at, a->feed_videos = yt->feed_videos, a->feed_count = yt->feed_count;
        a->feed_valid = yt->feed_valid, a->feed_cost = yt->feed_cost;
        yt->subs_ids = NULL, yt->subs_count = 0;
        yt->feed_videos = NULL, yt->feed_count = 0;
    }
    yt_signed_out(yt);
    Away *theirs = away_take(yt, now);
    if (a) a->next = yt->away, yt->away = a;
    if (theirs) {
        yt->subs_at = theirs->subs_at, yt->subs_ids = theirs->subs_ids, yt->subs_count = theirs->subs_count;
        yt->feed_at = theirs->feed_at, yt->feed_videos = theirs->feed_videos, yt->feed_count = theirs->feed_count;
        yt->feed_valid = theirs->feed_valid, yt->feed_cost = theirs->feed_cost;
        free(theirs);
    }
    /* A list under way ends by itself, without another question. Whoever waited for it hears when their time is up. */
    yt->fetching = NULL;
    yt->failed_at = 0;
    if (yt->renewing) renew_finish(yt, NULL, 0, "someone else is in use");
}

void youtube_person_gone(YouTube *yt, const char *id)
{
    Away *a = yt ? away_take(yt, id) : NULL;
    if (a) away_free(a);
}

static void on_warm_timer(Loop *loop, void *ctx)
{
    (void)loop;
    YouTube *yt = ctx;
    yt->warm_timer = 0;
    if (!yt->destroyed) start_refresh(yt);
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

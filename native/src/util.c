/* Home+ native: small helpers: logging to the service, toasts, strings and JSON, an app's name and colour. */
#include <ctype.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

/* ------------------------------------------------------------------ helpers */

void log_remote(const char *fmt, ...)
{
    char msg[600];
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(msg, sizeof msg, fmt, ap);
    va_end(ap);
    fprintf(stderr, "homeplus: %s\n", msg);
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "message", msg);
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/log", body, 0);
    free(body);
    cJSON_Delete(o);
}

void toast(const char *text, int ms)
{
    tex_free(&S.toast_tex);
    S.toast_tex = text_fit(S.f_medium, HINT_BIG, HINT_PX, text, 1300, &S.toast_w, &S.toast_h);
    S.toast_until = SDL_GetTicks() + ms;
    S.toast_t = S.toast_v = 0;
}

int toast_on(void) { return S.toast_tex && (Sint32)(S.toast_until - SDL_GetTicks()) > 0; }

/* snprintf for words a person reads: one too long for its buffer ends before the character it would have cut in two
 * (a Cyrillic letter is two bytes, a Chinese character three), never inside it */
int text_fmt(char *buf, size_t cap, const char *fmt, ...)
{
    va_list ap;
    va_start(ap, fmt);
    int n = vsnprintf(buf, cap, fmt, ap);
    va_end(ap);
    if (cap && n >= (int)cap) { /* cut: the last character kept, from its first byte, is it whole? */
        size_t end = cap - 1, i = end;
        while (i > 0 && ((unsigned char)buf[i - 1] & 0xC0) == 0x80) i--;
        if (i > 0) {
            unsigned char lead = (unsigned char)buf[i - 1];
            size_t len = lead >= 0xF0 ? 4 : lead >= 0xE0 ? 3 : lead >= 0xC0 ? 2 : 1;
            if (i - 1 + len > end) buf[i - 1] = 0;
        }
    }
    return n;
}

/* appends src to dst (capacity cap), cut short when full */
void append(char *dst, size_t cap, const char *src)
{
    size_t n = strlen(dst);
    if (n + 1 < cap) text_fmt(dst + n, cap - n, "%s", src);
}

/* The next character of a name as names are sorted: a letter in either case, with or without its accent, is one
 * letter (Latin, Greek and Cyrillic). Any other character is itself; a byte that starts none counts as one. */
static unsigned sort_letter(const unsigned char **s)
{
    static const char LATIN[] = /* U+00C0 to U+017F */
        "aaaaaaaceeeeiiiidnooooo\xD7ouuuuytsaaaaaaaceeeeiiiidnooooo\xF7ouuuuyty"
        "aaaaaaccccccccddddeeeeeeeeeegggggggghhhhiiiiiiiiiiiijjkkkllllllllllnnnnnnnnnoooooooorrrrrrssssssssttttttuuuuuuuuuuuuwwyyyzzzzzzs";
    static const struct { unsigned short last; char letter; } VIETNAMESE[] = { /* from U+1EA0 */
        { 0x1EB7, 'a' }, { 0x1EC7, 'e' }, { 0x1ECB, 'i' }, { 0x1EE3, 'o' }, { 0x1EF1, 'u' }, { 0x1EF9, 'y' } };
    const unsigned char *p = *s;
    int more = *p >= 0xF0 ? 3 : *p >= 0xE0 ? 2 : *p >= 0xC0 ? 1 : 0;
    unsigned c = more == 3 ? *p & 0x07 : more == 2 ? *p & 0x0F : more ? *p & 0x1F : *p;
    for (int i = 1; i <= more; i++) {
        if ((p[i] & 0xC0) != 0x80) { more = 0; c = *p; break; }
        c = c << 6 | (p[i] & 0x3F);
    }
    *s = p + more + 1;
    if (c < 0x80) return c >= 'A' && c <= 'Z' ? c + 32 : c;
    if (!more) return c;
    if (c >= 0xC0 && c <= 0x17F) return (unsigned char)LATIN[c - 0xC0];
    if (c == 0x1A0 || c == 0x1A1) return 'o';
    if (c == 0x1AF || c == 0x1B0) return 'u';
    if (c >= 0x1EA0)
        for (size_t i = 0; i < sizeof VIETNAMESE / sizeof *VIETNAMESE; i++) if (c <= VIETNAMESE[i].last) return (unsigned char)VIETNAMESE[i].letter;
    if (c >= 0x391 && c <= 0x3A9) return c + 32;
    if (c == 0x401 || c == 0x451) return 0x435; /* Yo, sorted as Ye */
    if (c >= 0x400 && c <= 0x40F) return c + 80;
    if (c >= 0x410 && c <= 0x42F) return c + 32;
    return c;
}

/* Which of two names comes first, as strcmp says it */
int name_cmp(const char *a, const char *b)
{
    const unsigned char *p = (const unsigned char *)a, *q = (const unsigned char *)b;
    while (*p && *q) {
        unsigned c = sort_letter(&p), d = sort_letter(&q);
        if (c != d) return c < d ? -1 : 1;
    }
    return !!*p - !!*q;
}

/* A name's first letter, as a capital where that's a letter of Latin-1, Greek or Cyrillic (what else there is stays as it is) */
void first_letter(const char *name, char *out, size_t cap)
{
    const unsigned char *p = (const unsigned char *)name;
    while (*p == ' ') p++;
    size_t n = *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : *p >= 0xC0 ? 2 : *p ? 1 : 0;
    if (strnlen((const char *)p, n) < n || n >= cap) n = 0;
    if (cap) memcpy(out, p, n), out[n] = 0;
    if (n == 1 && *out >= 'a' && *out <= 'z') *out -= 32;
    if (n != 2) return;
    unsigned c = (p[0] & 31u) << 6 | (p[1] & 63u);
    if ((c >= 0xE0 && c <= 0xFE && c != 0xF7) || (c >= 0x3B1 && c <= 0x3C9 && c != 0x3C2) || (c >= 0x430 && c <= 0x44F)) c -= 32;
    else if (c >= 0x450 && c <= 0x45F) c -= 80;
    else if (c >= 0x100 && c <= 0x137) c &= ~1u;
    else if (c >= 0x139 && c <= 0x148) c -= !(c & 1);
    else if (c >= 0x14A && c <= 0x177) c &= ~1u;
    else if (c >= 0x179 && c <= 0x17E) c -= !(c & 1);
    out[0] = (char)(0xC0 | c >> 6);
    out[1] = (char)(0x80 | (c & 63));
}

/* Copies at most max_chars UTF-8 characters of src into dst (capacity cap), collapsing
 * line breaks and runs of spaces, breaking at the last whole word when cut short, and
 * appending an ellipsis only when truncated. */
void text_truncate_chars(const char *src, char *dst, size_t cap, int max_chars)
{
    if (!cap) return;
    dst[0] = 0;
    if (!src || max_chars <= 0) return;

    size_t out = 0, last_space = 0;
    int chars = 0, truncated = 0, at_word_end = 0, in_space = 1;
    const unsigned char *p = (const unsigned char *)src;

    while (*p) {
        if (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') {
            p++;
            if (!in_space) {
                if (chars >= max_chars || out + 1 >= cap) {
                    while (*p == ' ' || *p == '\t' || *p == '\r' || *p == '\n') p++;
                    if (*p) {
                        truncated = 1;
                        at_word_end = 1;
                    }
                    break;
                }
                last_space = out;
                dst[out++] = ' ';
                chars++;
                in_space = 1;
            }
            continue;
        }
        in_space = 0;
        size_t clen = *p >= 0xF0 ? 4 : *p >= 0xE0 ? 3 : *p >= 0xC0 ? 2 : 1;
        size_t avail = 0;
        while (avail < clen && p[avail]) avail++;
        if (chars >= max_chars || out + avail >= cap) {
            truncated = 1;
            break;
        }
        memcpy(dst + out, p, avail);
        out += avail;
        p += avail;
        chars++;
    }

    while (out > 0 && dst[out - 1] == ' ') out--;
    if (!truncated) {
        dst[out] = 0;
        return;
    }

    if (cap <= 4) {
        dst[0] = 0;
        return;
    }
    size_t max_body = cap - 4;
    if (out > max_body) {
        out = max_body;
        while (out > 0 && ((unsigned char)dst[out] & 0xC0) == 0x80) out--;
        at_word_end = 0;
    }

    int next_sep = at_word_end || !*p || *p == ' ' || *p == '\t' || *p == '\r' || *p == '\n' ||
                   *p == ',' || *p == '.' || *p == ';' || *p == ':' || *p == '!' || *p == '?';
    if (!next_sep && last_space > 0 && last_space <= out && last_space >= out / 2)
        out = last_space;

    while (out > 0 && (dst[out - 1] == ' ' || dst[out - 1] == ',' || dst[out - 1] == ';' ||
                       dst[out - 1] == ':' || dst[out - 1] == '-' || dst[out - 1] == '.'))
        out--;

    memcpy(dst + out, "\xE2\x80\xA6", 4);
}

void copy_id(char *dst, const char *src)
{
    size_t n = strlen(src);
    if (n >= ID_LEN) n = ID_LEN - 1;
    memmove(dst, src, n);
    dst[n] = 0;
}

int parse_hex(const char *s, Uint8 out[3])
{
    unsigned v;
    if (!s || s[0] != '#' || strlen(s) != 7) return 0;
    for (int i = 1; i <= 6; i++)
        if (!isxdigit((unsigned char)s[i])) return 0;
    if (sscanf(s + 1, "%6x", &v) != 1) return 0;
    out[0] = (v >> 16) & 255;
    out[1] = (v >> 8) & 255;
    out[2] = v & 255;
    return 1;
}

const char *jstr(cJSON *o, const char *k)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsString(v) && v->valuestring ? v->valuestring : "";
}

double jnum(cJSON *o, const char *k)
{
    cJSON *v = cJSON_GetObjectItemCaseSensitive(o, k);
    return cJSON_IsNumber(v) ? v->valuedouble : 0;
}

App *item_app(int item)
{
    if (item < 0 || item >= S.nitems || S.items[item] < 0) return NULL;
    return &S.apps[S.items[item]];
}

/* case-insensitive substring test (SDL_strcasestr needs SDL 2.24; the TV has 2.0.14) */
int contains_ci(const char *hay, const char *needle)
{
    size_t n = strlen(needle);
    for (; *hay; hay++) {
        size_t i = 0;
        while (i < n && hay[i] && tolower((unsigned char)hay[i]) == tolower((unsigned char)needle[i])) i++;
        if (i == n) return 1;
    }
    return 0;
}

/* Other apps for Jellyfin and Plex, from Homebrew Channel, whose names don't say so (webosbrew/apps-repo) */
static const struct { const char *id; int src; } CLIENTS[] = {
    { "org.litefin.app", SRC_JELLYFIN },   /* Litefin */
    { "org.moonfin.webos", SRC_JELLYFIN }, /* Moonfin */
    { "com.breezyfin.app", SRC_JELLYFIN }, /* Breezyfin */
    { "com.ocenfin.app", SRC_JELLYFIN },   /* OcenFin */
    { "com.sostk.nativejelly", SRC_JELLYFIN }, /* Native Jelly */
    { "com.beb.plxnative", SRC_PLEX },     /* PlxNative */
};

/* The media source an app's Top Shelf shows, by its id or name (store builds differ). */
int media_source(const App *a)
{
    if (!a) return SRC_NONE;
    for (size_t i = 0; i < sizeof CLIENTS / sizeof *CLIENTS; i++)
        if (!strcmp(a->id, CLIENTS[i].id)) return CLIENTS[i].src;
    if (contains_ci(a->id, "stremio") || contains_ci(a->title, "stremio")) return SRC_STREMIO;
    if (contains_ci(a->id, "jellyfin") || contains_ci(a->title, "jellyfin")) return SRC_JELLYFIN;
    if (contains_ci(a->id, "plex") || contains_ci(a->title, "plex") || !strcmp(a->id, "cdp-30")) return SRC_PLEX;
    if (contains_ci(a->id, "emby") || contains_ci(a->title, "emby")) return SRC_EMBY;
    return SRC_NONE;
}

/* An app's short name: LG's titles can be long ("Spotify - Music and Podcasts"),
 * so labels stop at the first " - " or ": " (tvOS shows short names too). */
void short_title(const App *a, char *out, size_t cap)
{
    text_fmt(out, cap, "%s", a->title);
    static const char *const cuts[] = { " - ", " \xE2\x80\x93 ", " \xE2\x80\x94 ", ": " };
    for (size_t i = 0; i < sizeof cuts / sizeof *cuts; i++) {
        char *c = strstr(out, cuts[i]);
        if (c && c - out >= 3) *c = 0;
    }
}

int is_hidden(const char *id)
{
    for (int i = 0; i < S.nhidden; i++) if (!strcmp(S.hidden[i], id)) return 1;
    return 0;
}

void app_color(const App *a, Uint8 *r, Uint8 *g, Uint8 *b)
{
    if (a && (a->has_col || a->fullbleed)) {
        *r = a->col[0]; *g = a->col[1]; *b = a->col[2];
    } else {
        *r = 70; *g = 70; *b = 82;
    }
}

/* The first of n items to show, `visible` at a time, so that item i stays in view
 * with `margin` items around it: the list only scrolls when i would get closer
 * to an edge than that (or leave it). */
int keep_in_view(int first, int i, int visible, int n, int margin)
{
    if (first > i - margin) first = i - margin;
    if (first < i + margin - (visible - 1)) first = i + margin - (visible - 1);
    if (first > n - visible) first = n - visible;
    return first < 0 ? 0 : first;
}

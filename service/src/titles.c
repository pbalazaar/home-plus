/* A film's or a series' name. See titles.h. */
#include "titles.h"

#include <ctype.h>
#include <stdlib.h>
#include <string.h>
#include <sys/types.h>

#include "js.h"
#include "util.h"

/* a and b's first n bytes are the same letters, in any case (ASCII, and Latin's accented ones) */
static int same_letters(const char *a, const char *b, size_t n)
{
    for (size_t i = 0; i < n; ) {
        unsigned char ca = (unsigned char)a[i];
        unsigned char cb = (unsigned char)b[i];
        if (ca < 0x80 && cb < 0x80) {
            if (tolower(ca) != tolower(cb)) return 0;
            i++;
        } else if (ca == 0xC3 && cb == 0xC3 && i + 1 < n) {
            unsigned char la = (unsigned char)a[i + 1];
            unsigned char lb = (unsigned char)b[i + 1];
            if (la >= 0x80 && la <= 0x9E && la != 0x97) la = (unsigned char)(la + 0x20);
            if (lb >= 0x80 && lb <= 0x9E && lb != 0x97) lb = (unsigned char)(lb + 0x20);
            if (la != lb) return 0;
            i += 2;
        } else {
            if (ca != cb) return 0;
            i++;
        }
    }
    return 1;
}

/* Where the word for "season" that ends at `end` starts, or -1 */
static ssize_t season_word_before(const char *s, size_t end)
{
    static const char *const WORDS[] = {
        "Season", "Stagione", "Staffel", "Saison", "Temporada",
        "Seizoen", "Sezon", "S\xC3\xA4song", "\xC3\x89vad"
    };
    for (size_t i = 0; i < sizeof WORDS / sizeof WORDS[0]; i++) {
        size_t wl = strlen(WORDS[i]);
        if (end >= wl && same_letters(s + end - wl, WORDS[i], wl)) {
            return (ssize_t)(end - wl);
        }
    }
    return -1;
}

/* " (Season 2)" at its end */
static void strip_paren_season(char *s)
{
    size_t len = strlen(s);
    if (len < 4 || s[len - 1] != ')') return;
    size_t i = len - 1;
    size_t d_end = i;
    while (i > 0 && isdigit((unsigned char)s[i - 1])) i--;
    if (i == d_end) return;
    size_t ws_end = i;
    i = js_trim_end(s, i);
    if (i == ws_end) return;
    ssize_t ws = season_word_before(s, i);
    if (ws <= 0 || s[ws - 1] != '(') return;
    s[js_trim_end(s, (size_t)(ws - 1))] = '\0';
}

/* ": Season 2" at its end */
static void strip_sep_season(char *s)
{
    size_t len = strlen(s);
    size_t i = len;
    while (i > 0 && isdigit((unsigned char)s[i - 1])) i--;
    if (i == len) return;
    size_t ws_end = i;
    i = js_trim_end(s, i);
    if (i == ws_end) return;
    ssize_t ws = season_word_before(s, i);
    if (ws < 0) return;
    size_t j = js_trim_end(s, (size_t)ws);
    if (j == 0) return;
    char sep = s[j - 1];
    if (sep != '-' && sep != ':' && sep != '|') return;
    s[js_trim_end(s, j - 1)] = '\0';
}

/* ": Limited Series" or " - Part 2" at its end */
static void strip_sep_edition(char *s)
{
    size_t len = strlen(s);
    ssize_t word_start = -1;

    static const char *const FIXED[] = { "Limited Series", "Miniseries", "Miniserie" };
    for (size_t k = 0; k < sizeof FIXED / sizeof FIXED[0]; k++) {
        size_t wl = strlen(FIXED[k]);
        if (len >= wl && same_letters(s + len - wl, FIXED[k], wl)) {
            word_start = (ssize_t)(len - wl);
            break;
        }
    }
    if (word_start < 0) {
        size_t i = len;
        while (i > 0 && isdigit((unsigned char)s[i - 1])) i--;
        if (i < len) {
            size_t ws_end = i;
            i = js_trim_end(s, i);
            if (i < ws_end) {
                static const char *const PARTS[] = { "Partie", "Parte", "Part", "Teil" };
                for (size_t k = 0; k < sizeof PARTS / sizeof PARTS[0]; k++) {
                    size_t wl = strlen(PARTS[k]);
                    if (i >= wl && same_letters(s + i - wl, PARTS[k], wl)) {
                        word_start = (ssize_t)(i - wl);
                        break;
                    }
                }
            }
        }
    }
    if (word_start < 0) return;
    size_t j = js_trim_end(s, (size_t)word_start);
    if (j == 0) return;
    char sep = s[j - 1];
    if (sep != '-' && sep != ':' && sep != '|') return;
    s[js_trim_end(s, j - 1)] = '\0';
}

char *title_clean(const char *input, int *year)
{
    *year = 0;
    char *title = strdup(input ? input : "");
    if (!title) return NULL;
    js_trim(title);

    size_t len = strlen(title);
    if (len >= 7 && title[len - 1] == ')' && title[len - 6] == '(') {
        const char *y = title + len - 5;
        if (((y[0] == '1' && y[1] == '9') || (y[0] == '2' && y[1] == '0')) &&
            isdigit((unsigned char)y[2]) && isdigit((unsigned char)y[3])) {
            size_t ws_end = len - 6;
            size_t p = js_trim_end(title, ws_end);
            if (p < ws_end) {
                *year = atoi(y);
                title[p] = '\0';
                js_trim(title);
            }
        }
    }

    strip_paren_season(title);
    strip_sep_season(title);
    strip_sep_edition(title);
    js_trim(title);
    return title;
}

char *title_letters(const char *s)
{
    StrBuf sb;
    sb_init(&sb);
    if (!s) return sb_take(&sb);
    for (const unsigned char *p = (const unsigned char *)s; *p; p++) {
        unsigned char c = *p;
        if (c == '+') sb_puts(&sb, "plus");
        else if (c >= 'A' && c <= 'Z') sb_putc(&sb, (char)(c + ('a' - 'A')));
        else if ((c >= 'a' && c <= 'z') || (c >= '0' && c <= '9')) sb_putc(&sb, (char)c);
        else if (c == 0xC4 && p[1] == 0xB0) sb_putc(&sb, 'i'), p++; /* a Turkish capital I with a dot, */
        else if (c == 0xE2 && p[1] == 0x84 && p[2] == 0xAA) sb_putc(&sb, 'k'), p += 2; /* and the kelvin sign: */
        /* the only letters outside ASCII that have a lower case inside it */
    }
    return sb_take(&sb);
}

int is_imdb_id(const char *s)
{
    if (!s || s[0] != 't' || s[1] != 't' || !isdigit((unsigned char)s[2])) return 0;
    return s[2 + strspn(s + 2, "0123456789")] == '\0';
}

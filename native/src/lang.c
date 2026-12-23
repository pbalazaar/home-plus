/* Home+ native: lang.c. Home+'s texts in the language in use (lang.h). A language's file is somebody
 * else's text and is read as such: no file over MAX_FILE, no entry over MAX_TEXT, and none whose placeholders
 * differ from its English's, since many of these texts are printf formats. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "cJSON.h"
#include "lang.h"

#define MAX_FILE (512 * 1024)
#define MAX_TEXT 2000 /* bytes: About's text, the longest, is under 700 in English */
#define MAX_SPECS 8   /* conversions in one text: the most today is three */
#define SPEC_LEN 12

typedef struct {
    const char *english, *text; /* both inside tree */
} Entry;

static cJSON *tree;
static Entry *table; /* sorted by english */
static int ntable;
static char tag[16] = "en";
static char folder[1024]; /* the languages' files, ending in its slash: lang_start finds it */
static unsigned changes;  /* how many times the texts have changed (lang_stale) */

typedef struct {
    int n, numbered;
    int num[MAX_SPECS];          /* "%2$s": 2; "%s": 0 */
    char s[MAX_SPECS][SPEC_LEN]; /* without the number: "%-3d" is "-3d" */
} Specs;

/* A format's conversions, in order. 0 if it has a "%" that starts none ("%%" is a percent sign), or more
 * of them than any text of Home+'s. What stands between the "%" and the conversion (flags, a width, a
 * precision, a size) is kept as written and only ever compared: "%02d" isn't "%d". service/src/lang.c has the
 * same rule, and test/fixtures/placeholders.json holds both to it. */
static int specs(const char *p, Specs *o)
{
    memset(o, 0, sizeof *o);
    for (; *p; p++) {
        if (*p != '%') continue;
        if (*++p == '%') continue;
        if (o->n == MAX_SPECS) return 0;
        const char *d = p;
        while (*d >= '0' && *d <= '9') d++;
        if (d > p && *d == '$') {
            int k = 0;
            for (; p < d; p++)
                if (k <= MAX_SPECS) k = k * 10 + (*p - '0');
            o->num[o->n] = k;
            o->numbered++;
            p = d + 1;
        }
        char *out = o->s[o->n];
        size_t len = 0;
        while (*p && strchr("-+ #0123456789.hlzjtL", *p)) {
            if (len + 3 > SPEC_LEN) return 0; /* room for this one, the conversion and the end */
            out[len++] = *p++;
        }
        if (!*p || !strchr("diouxXeEfgGcs", *p)) return 0;
        out[len++] = *p;
        out[len] = 0;
        o->n++;
    }
    return 1;
}

int lang_same_format(const char *english, const char *translation)
{
    Specs a, b;
    if (!english || !translation || !specs(english, &a) || !specs(translation, &b) || a.numbered) return 0;
    if (!b.numbered) {
        if (a.n != b.n) return 0;
        for (int i = 0; i < a.n; i++)
            if (strcmp(a.s[i], b.s[i])) return 0;
        return 1;
    }
    if (b.numbered != b.n) return 0; /* printf takes them all numbered, or none */
    int used[MAX_SPECS] = { 0 };
    for (int i = 0; i < b.n; i++) {
        int k = b.num[i];
        if (k < 1 || k > a.n || strcmp(b.s[i], a.s[k - 1])) return 0;
        used[k - 1] = 1;
    }
    for (int i = 0; i < a.n; i++)
        if (!used[i]) return 0; /* printf can't step over an argument nobody names */
    return 1;
}

static int by_english(const void *a, const void *b)
{
    return strcmp(((const Entry *)a)->english, ((const Entry *)b)->english);
}

const char *T(const char *english)
{
    if (!ntable || !english) return english;
    Entry key = { english, NULL };
    Entry *e = bsearch(&key, table, (size_t)ntable, sizeof *table, by_english);
    return e ? e->text : english;
}

void lang_clear(void)
{
    free(table);
    cJSON_Delete(tree);
    table = NULL;
    tree = NULL;
    ntable = 0;
    snprintf(tag, sizeof tag, "en");
    changes++;
}

/* "de", "pt-BR", "zh-Hans": what a file is named, and nothing that could name another folder */
static int tag_ok(const char *t)
{
    size_t n = strlen(t);
    if (n < 2 || n >= sizeof tag) return 0;
    for (size_t i = 0; i < n; i++) {
        int letter = (t[i] >= 'a' && t[i] <= 'z') || (t[i] >= 'A' && t[i] <= 'Z');
        if (!letter && (i < 2 || !((t[i] >= '0' && t[i] <= '9') || t[i] == '-'))) return 0;
    }
    return t[n - 1] != '-';
}

int lang_load(const char *path)
{
    /* the tag is the file's name: ".../de.json" is "de" */
    const char *name = strrchr(path, '/'), *dot = strrchr(path, '.');
    name = name ? name + 1 : path;
    char t[sizeof tag] = "";
    if (dot > name && (size_t)(dot - name) < sizeof t) memcpy(t, name, (size_t)(dot - name));
    if (!tag_ok(t)) return -1;

    FILE *f = fopen(path, "rb");
    if (!f) return -1;
    char *buf = malloc(MAX_FILE + 2);
    size_t n = buf ? fread(buf, 1, MAX_FILE + 1, f) : 0;
    fclose(f);
    cJSON *root = NULL;
    if (n && n <= MAX_FILE) {
        buf[n] = 0;
        root = cJSON_Parse(buf);
    }
    free(buf);
    cJSON *strings = cJSON_GetObjectItemCaseSensitive(root, "strings");
    int count = cJSON_IsObject(strings) ? cJSON_GetArraySize(strings) : -1;
    Entry *e = count < 0 ? NULL : calloc((size_t)count + 1, sizeof *e);
    if (!e) {
        cJSON_Delete(root);
        return -1;
    }
    int kept = 0;
    for (cJSON *c = strings->child; c; c = c->next) {
        if (!c->string || !c->string[0] || !cJSON_IsString(c)) continue;
        if (!c->valuestring[0] || strlen(c->valuestring) > MAX_TEXT) continue;
        if (!lang_same_format(c->string, c->valuestring)) continue;
        e[kept].english = c->string;
        e[kept++].text = c->valuestring;
    }
    qsort(e, (size_t)kept, sizeof *e, by_english);
    lang_clear();
    tree = root;
    table = e;
    ntable = kept;
    snprintf(tag, sizeof tag, "%s", t);
    return kept;
}

/* the file of the language tag names, in the languages' folder */
static int load_tag(const char *t)
{
    char path[sizeof folder + 48]; /* (a tag is under 16 bytes: tag_ok) */
    snprintf(path, sizeof path, "%s%s.json", folder, t);
    return lang_load(path);
}

int lang_start(const char *base)
{
    char path[1024], t[32];
    const char *env = getenv("HOMEPLUS_LOCALES_DIR");
    if (env && *env) snprintf(folder, sizeof folder, "%s/", env);
    else snprintf(folder, sizeof folder, "%sassets/locales/", base ? base : "");
    env = getenv("HOMEPLUS_LANGUAGE_FILE");
    if (env && *env) snprintf(path, sizeof path, "%s", env);
    else snprintf(path, sizeof path, "%slanguage", base ? base : "");
    FILE *f = fopen(path, "r");
    if (!f) return 0;
    size_t n = fread(t, 1, sizeof t - 1, f);
    fclose(f);
    while (n && (t[n - 1] == '\n' || t[n - 1] == '\r' || t[n - 1] == ' ')) n--;
    t[n] = 0;
    if (!tag_ok(t) || !strcmp(t, "en")) return 0;
    return load_tag(t);
}

int lang_use(const char *t)
{
    if (!t || !tag_ok(t) || !strcmp(t, tag)) return 0;
    if (!strcmp(t, "en")) {
        lang_clear();
        return 1;
    }
    return load_tag(t) >= 0;
}

int lang_stale(unsigned *seen)
{
    if (*seen == changes) return 0;
    *seen = changes;
    return 1;
}

const char *lang_tag(void)
{
    return tag;
}

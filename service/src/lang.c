/* Home+ native service: localization. See lang.h. */
#include "lang.h"
#include "js.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define SPEC_LEN 12

/* ------------------------------------------------------------------ specs / format rule */

typedef struct {
    int n, numbered;
    int num[LANG_MAX_SPECS];
    char s[LANG_MAX_SPECS][SPEC_LEN];
} Specs;

static int parse_specs(const char *p, Specs *o)
{
    memset(o, 0, sizeof *o);
    if (!p) return 0;
    for (; *p; p++) {
        if (*p != '%') continue;
        if (*++p == '%') continue;
        if (o->n == LANG_MAX_SPECS) return 0;
        const char *d = p;
        while (*d >= '0' && *d <= '9') d++;
        if (d > p && *d == '$') {
            int k = 0;
            for (; p < d; p++) {
                if (k <= LANG_MAX_SPECS) k = k * 10 + (*p - '0');
            }
            o->num[o->n] = k;
            o->numbered++;
            p = d + 1;
        }
        char *out = o->s[o->n];
        size_t len = 0;
        while (*p && strchr("-+ #0123456789.hlzjtL", *p)) {
            if (len + 3 > SPEC_LEN) return 0;
            out[len++] = *p++;
        }
        if (!*p || !strchr("diouxXeEfgGcs", *p)) return 0;
        out[len++] = *p;
        out[len] = '\0';
        o->n++;
    }
    return 1;
}

int lang_specs_valid(const char *text)
{
    Specs s;
    return parse_specs(text, &s);
}

int lang_same_format(const char *english, const char *translation)
{
    Specs a, b;
    if (!english || !translation || !parse_specs(english, &a) || !parse_specs(translation, &b) || a.numbered)
        return 0;
    if (!b.numbered) {
        if (a.n != b.n) return 0;
        for (int i = 0; i < a.n; i++) {
            if (strcmp(a.s[i], b.s[i]) != 0) return 0;
        }
        return 1;
    }
    if (b.numbered != b.n) return 0;
    int used[LANG_MAX_SPECS] = { 0 };
    for (int i = 0; i < b.n; i++) {
        int k = b.num[i];
        if (k < 1 || k > a.n || strcmp(b.s[i], a.s[k - 1]) != 0) return 0;
        used[k - 1] = 1;
    }
    for (int i = 0; i < a.n; i++) {
        if (!used[i]) return 0;
    }
    return 1;
}

/* ------------------------------------------------------------------ tag validation */

static int tag_ok(const char *t)
{
    if (!t) return 0;
    size_t n = strlen(t);
    if (n < 2 || n > 15) return 0;
    for (size_t i = 0; i < n; i++) {
        int letter = (t[i] >= 'a' && t[i] <= 'z') || (t[i] >= 'A' && t[i] <= 'Z');
        if (i < 2) {
            if (!letter) return 0;
        } else {
            int digit = t[i] >= '0' && t[i] <= '9';
            if (!letter && !digit && t[i] != '-') return 0;
        }
    }
    return t[n - 1] != '-';
}

static int tmdb_ok(const char *s)
{
    return s && strlen(s) == 5 &&
           s[0] >= 'a' && s[0] <= 'z' &&
           s[1] >= 'a' && s[1] <= 'z' &&
           s[2] == '-' &&
           s[3] >= 'A' && s[3] <= 'Z' &&
           s[4] >= 'A' && s[4] <= 'Z';
}

/* ------------------------------------------------------------------ active language table */

typedef struct {
    const char *english;
    const char *text;
    const cJSON *item;
    int order; /* its place in the file: of a key written twice the last counts, as in JSON.parse */
} Entry;

static cJSON *active_tree;
static Entry *active_table;
static int active_count;
static char active_tag[16] = "en";
static char active_tmdb[16] = "en-US";

static int by_english(const void *a, const void *b)
{
    return strcmp(((const Entry *)a)->english, ((const Entry *)b)->english);
}

static int by_english_then_order(const void *a, const void *b)
{
    int c = by_english(a, b);
    return c ? c : ((const Entry *)a)->order - ((const Entry *)b)->order;
}

void lang_clear(void)
{
    free(active_table);
    cJSON_Delete(active_tree);
    active_table = NULL;
    active_tree = NULL;
    active_count = 0;
    snprintf(active_tag, sizeof active_tag, "en");
    snprintf(active_tmdb, sizeof active_tmdb, "en-US");
}

const char *lang_tag(void) { return active_tag; }
const char *lang_tmdb(void) { return active_tmdb; }

static cJSON *parse_locale_file(const char *path, LangInfo *meta)
{
    const char *base = strrchr(path, '/');
    base = base ? base + 1 : path;
    const char *dot = strrchr(base, '.');
    if (!dot || strcmp(dot, ".json") != 0) return NULL;
    size_t tlen = (size_t)(dot - base);
    if (tlen >= sizeof meta->tag) return NULL;
    char t[16];
    memcpy(t, base, tlen);
    t[tlen] = '\0';
    if (!tag_ok(t)) return NULL;

    struct stat st;
    if (stat(path, &st) < 0 || !S_ISREG(st.st_mode) || st.st_size > LANG_MAX_FILE) return NULL;

    size_t len = 0;
    char *raw = read_file_all(path, LANG_MAX_FILE, &len);
    if (!raw) return NULL;
    /* a whole JSON value and nothing else: no byte order mark before it, nothing after it */
    cJSON *root = strncmp(raw, "\xEF\xBB\xBF", 3) ? js_parse(raw, len) : NULL;
    free(raw);
    if (!root || !cJSON_IsObject(root)) {
        cJSON_Delete(root);
        return NULL;
    }
    cJSON *strings = cJSON_GetObjectItemCaseSensitive(root, "strings");
    if (!cJSON_IsObject(strings)) {
        cJSON_Delete(root);
        return NULL;
    }

    if (meta) {
        memset(meta, 0, sizeof *meta);
        snprintf(meta->tag, sizeof meta->tag, "%s", t);
        cJSON *name = cJSON_GetObjectItemCaseSensitive(root, "name");
        int named = cJSON_IsString(name) && name->valuestring[0] && strlen(name->valuestring) < sizeof meta->name;
        snprintf(meta->name, sizeof meta->name, "%s", named ? name->valuestring : t);
        cJSON *status = cJSON_GetObjectItemCaseSensitive(root, "status");
        snprintf(meta->status, sizeof meta->status, "%s",
                 (cJSON_IsString(status) && !strcmp(status->valuestring, "checked")) ? "checked" : "draft");
        cJSON *tmdb = cJSON_GetObjectItemCaseSensitive(root, "tmdb");
        snprintf(meta->tmdb, sizeof meta->tmdb, "%s",
                 (cJSON_IsString(tmdb) && tmdb_ok(tmdb->valuestring)) ? tmdb->valuestring : "en-US");
    }
    return root;
}

int lang_read_meta(const char *path, LangInfo *out)
{
    if (!path || !out) return -1;
    cJSON *root = parse_locale_file(path, out);
    if (!root) return -1;
    cJSON_Delete(root);
    return 0;
}

int lang_use(const char *wanted, const char *locales_dir)
{
    lang_clear();
    if (!wanted || !wanted[0] || !strcmp(wanted, "en")) return 1;
    if (!tag_ok(wanted) || !locales_dir || !locales_dir[0]) return 0;

    char path[2048];
    int n = snprintf(path, sizeof path, "%s/%s.json", locales_dir, wanted);
    if (n < 0 || (size_t)n >= sizeof path) return 0;

    LangInfo meta;
    cJSON *root = parse_locale_file(path, &meta);
    if (!root) return 0;

    cJSON *strings = cJSON_GetObjectItemCaseSensitive(root, "strings");
    int total = cJSON_GetArraySize(strings);
    Entry *tbl = calloc((size_t)(total > 0 ? total : 1), sizeof *tbl);
    if (!tbl) {
        cJSON_Delete(root);
        return 0;
    }
    int n_entries = 0;
    for (cJSON *c = strings->child; c && n_entries < total; c = c->next) {
        if (!c->string) continue;
        tbl[n_entries].english = c->string;
        tbl[n_entries].item = c;
        tbl[n_entries].order = n_entries;
        n_entries++;
    }
    qsort(tbl, (size_t)n_entries, sizeof *tbl, by_english_then_order);
    int kept = 0;
    for (int i = 0; i < n_entries; i++) {
        const cJSON *c = tbl[i].item;
        if (i + 1 < n_entries && !strcmp(tbl[i].english, tbl[i + 1].english)) continue;
        if (!c->string[0] || !cJSON_IsString(c)) continue;
        if (!c->valuestring[0] || strlen(c->valuestring) > LANG_MAX_TEXT) continue;
        if (!lang_same_format(c->string, c->valuestring)) continue;
        tbl[kept].english = c->string;
        tbl[kept].text = c->valuestring;
        kept++;
    }

    active_tree = root;
    active_table = tbl;
    active_count = kept;
    snprintf(active_tag, sizeof active_tag, "%s", meta.tag);
    snprintf(active_tmdb, sizeof active_tmdb, "%s", meta.tmdb);
    return 1;
}

const char *tr(const char *english)
{
    if (!english || !active_count) return english;
    Entry key = { .english = english };
    Entry *e = bsearch(&key, active_table, (size_t)active_count, sizeof *active_table, by_english);
    return e ? e->text : english;
}

char *lang_fmt_dup(const char *fmt, ...)
{
    if (!fmt) return NULL;
    va_list ap, ap2;
    va_start(ap, fmt);
    va_copy(ap2, ap);
    int n = vsnprintf(NULL, 0, fmt, ap);
    va_end(ap);
    if (n < 0) {
        va_end(ap2);
        return strdup(fmt);
    }
    char *out = malloc((size_t)n + 1);
    if (!out) {
        va_end(ap2);
        return NULL;
    }
    vsnprintf(out, (size_t)n + 1, fmt, ap2);
    va_end(ap2);
    return out;
}

/* ------------------------------------------------------------------ problem / shown */

typedef struct {
    int is_int;
    int ival;
    char *sval;
} ProbArg;

struct LangProblem {
    int raw;
    char *english;
    char *message;
    int nargs;
    ProbArg args[LANG_MAX_SPECS];
};

static char *fill_args(const char *tpl, const ProbArg *args, int nargs)
{
    if (!tpl) return NULL;
    if (nargs <= 0) return strdup(tpl);
    StrBuf sb;
    sb_init(&sb);
    int next = 0;
    for (const char *p = tpl; *p;) {
        if (*p != '%') {
            sb_putc(&sb, *p++);
            continue;
        }
        if (p[1] == '%') {
            sb_putc(&sb, '%');
            p += 2;
            continue;
        }
        const char *q = p + 1;
        int num = 0;
        const char *d = q;
        while (*d >= '0' && *d <= '9') d++;
        if (d > q && *d == '$') {
            for (const char *r = q; r < d; r++) num = num * 10 + (*r - '0');
            q = d + 1;
        }
        if (*q == 's' || *q == 'd') {
            int idx = num > 0 ? num - 1 : next++;
            if (idx >= 0 && idx < nargs) {
                if (args[idx].is_int) sb_printf(&sb, "%d", args[idx].ival);
                else sb_puts(&sb, args[idx].sval ? args[idx].sval : "");
            }
            p = q + 1;
        } else {
            sb_putc(&sb, *p++);
        }
    }
    return sb_take(&sb);
}

LangProblem *problem(const char *english, ...)
{
    if (!english) return NULL;
    LangProblem *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->english = strdup(english);
    if (!p->english) { free(p); return NULL; }

    Specs sp;
    int all_sd = parse_specs(english, &sp) && !sp.numbered;
    if (all_sd) {
        for (int i = 0; i < sp.n; i++) {
            if (strcmp(sp.s[i], "s") != 0 && strcmp(sp.s[i], "d") != 0) {
                all_sd = 0;
                break;
            }
        }
    }
    if (all_sd && sp.n > 0) {
        va_list ap;
        va_start(ap, english);
        for (int i = 0; i < sp.n; i++) {
            if (sp.s[i][0] == 's') {
                const char *s = va_arg(ap, const char *);
                p->args[p->nargs].is_int = 0;
                p->args[p->nargs].sval = strdup(s ? s : "");
                p->nargs++;
            } else {
                p->args[p->nargs].is_int = 1;
                p->args[p->nargs].ival = va_arg(ap, int);
                p->nargs++;
            }
        }
        va_end(ap);
        p->message = fill_args(english, p->args, p->nargs);
    } else if (all_sd && strstr(english, "%%") != NULL) {
        /* Unescape %% to % for printf-style literal percent */
        StrBuf sb;
        sb_init(&sb);
        for (const char *q = english; *q; q++) {
            if (q[0] == '%' && q[1] == '%') { sb_putc(&sb, '%'); q++; }
            else sb_putc(&sb, *q);
        }
        p->message = sb_take(&sb);
    } else {
        p->message = strdup(english);
    }
    /* with nothing to fill in, the text shown is the message's: looked up as that, "%%" written as "%" */
    if (p->nargs == 0 && p->message) {
        char *unfilled = strdup(p->message);
        if (unfilled) {
            free(p->english);
            p->english = unfilled;
        }
    }
    return p;
}

LangProblem *problem_raw(const char *msg)
{
    if (!msg) return NULL;
    LangProblem *p = calloc(1, sizeof *p);
    if (!p) return NULL;
    p->raw = 1;
    p->message = strdup(msg);
    return p;
}

void problem_free(LangProblem *p)
{
    if (!p) return;
    free(p->english);
    free(p->message);
    for (int i = 0; i < p->nargs; i++) free(p->args[i].sval);
    free(p);
}

const char *problem_message(const LangProblem *p)
{
    return p && p->message ? p->message : "";
}

char *lang_shown(const LangProblem *p)
{
    if (!p) return NULL;
    if (p->raw) return p->message ? strdup(tr(p->message)) : NULL;
    const char *tpl = tr(p->english);
    if (p->nargs == 0) return strdup(tpl);
    return fill_args(tpl, p->args, p->nargs);
}

char *lang_shown_str(const char *msg)
{
    return msg ? strdup(tr(msg)) : NULL;
}

/* ------------------------------------------------------------------ languages() listing */

typedef struct {
    char path[1024];
    int64_t mtime_ns;
    off_t size;
    LangInfo info;
} CachedLang;

static CachedLang *list_cache;
static size_t list_cache_n, list_cache_cap;

void lang_reset_list_cache(void)
{
    free(list_cache);
    list_cache = NULL;
    list_cache_n = list_cache_cap = 0;
}

/* A name's letters as they're compared: Latin ones without their marks, all in lower case (as the names of
 * languages Home+ has would be after NFD, with the combining marks taken out, lowercased). */
static uint32_t fold(uint32_t cp)
{
    if (cp >= 'A' && cp <= 'Z') return cp + 32;
    if (cp >= 0x391 && cp <= 0x3AB && cp != 0x3A2) return cp + 32; /* Greek capitals */
    if (cp >= 0x410 && cp <= 0x42F) return cp + 32;                /* Cyrillic capitals */
    if (cp >= 0x400 && cp <= 0x40F) return cp + 80;
    /* Latin-1 Supplement U+00C0..U+00FF */
    static const char L1[64] = {
        'a','a','a','a','a','a','a','c','e','e','e','e','i','i','i','i', /* C0..CF */
        'd','n','o','o','o','o','o', 0 ,'o','u','u','u','u','y','t','s', /* D0..DF */
        'a','a','a','a','a','a','a','c','e','e','e','e','i','i','i','i', /* E0..EF */
        'd','n','o','o','o','o','o', 0 ,'o','u','u','u','u','y','t','y'  /* F0..FF */
    };
    if (cp >= 0xC0 && cp <= 0xFF && L1[cp - 0xC0]) return (uint32_t)(unsigned char)L1[cp - 0xC0];
    /* Latin Extended-A U+0100..U+017F */
    static const char LA[128] = {
        'a','a','a','a','a','a','c','c','c','c','c','c','c','c','d','d', /* 100..10F */
        'd','d','e','e','e','e','e','e','e','e','e','e','g','g','g','g', /* 110..11F */
        'g','g','g','g','h','h','h','h','i','i','i','i','i','i','i','i', /* 120..12F */
        'i','i','i','i','j','j','k','k','k','l','l','l','l','l','l','l', /* 130..13F */
        'l','l','l','n','n','n','n','n','n','n','n','n','o','o','o','o', /* 140..14F */
        'o','o','o','o','r','r','r','r','r','r','s','s','s','s','s','s', /* 150..15F */
        's','s','t','t','t','t','t','t','u','u','u','u','u','u','u','u', /* 160..16F */
        'u','u','u','u','w','w','y','y','y','z','z','z','z','z','z','s'  /* 170..17F */
    };
    if (cp >= 0x100 && cp <= 0x17F) return (uint32_t)(unsigned char)LA[cp - 0x100];
    /* Vietnamese Latin Extended Additional (U+1EA0..U+1EF9) */
    if (cp >= 0x1EA0 && cp <= 0x1EB7) return 'a';
    if (cp >= 0x1EB8 && cp <= 0x1EC7) return 'e';
    if (cp >= 0x1EC8 && cp <= 0x1ECB) return 'i';
    if (cp >= 0x1ECC && cp <= 0x1EE3) return 'o';
    if (cp >= 0x1EE4 && cp <= 0x1EF1) return 'u';
    if (cp >= 0x1EF2 && cp <= 0x1EF9) return 'y';
    return cp;
}

static uint32_t utf8_next(const unsigned char **pp)
{
    const unsigned char *p = *pp;
    uint32_t c = *p++;
    if (c < 0x80) { *pp = p; return c; }
    if ((c & 0xE0) == 0xC0 && p[0]) {
        c = ((c & 0x1F) << 6) | (p[0] & 0x3F);
        *pp = p + 1;
        return c;
    }
    if ((c & 0xF0) == 0xE0 && p[0] && p[1]) {
        c = ((c & 0x0F) << 12) | ((p[0] & 0x3F) << 6) | (p[1] & 0x3F);
        *pp = p + 2;
        return c;
    }
    if ((c & 0xF8) == 0xF0 && p[0] && p[1] && p[2]) {
        c = ((c & 0x07) << 18) | ((p[0] & 0x3F) << 12) | ((p[1] & 0x3F) << 6) | (p[2] & 0x3F);
        *pp = p + 3;
        return c;
    }
    *pp = p;
    return c;
}

/* the next letter of a name as compared, 0 at its end */
static uint32_t next_folded(const unsigned char **p)
{
    while (**p) {
        uint32_t c = utf8_next(p);
        if (c >= 0x0300 && c <= 0x036F) continue; /* a combining mark, for a name written decomposed */
        return fold(c);
    }
    return 0;
}

static int cmp_folded(const char *a, const char *b)
{
    const unsigned char *pa = (const unsigned char *)a;
    const unsigned char *pb = (const unsigned char *)b;
    for (;;) {
        uint32_t ca = next_folded(&pa), cb = next_folded(&pb);
        if (ca != cb) return ca < cb ? -1 : 1;
        if (!ca) return 0;
    }
}

static int cmp_lang_info(const void *a, const void *b)
{
    const LangInfo *la = a, *lb = b;
    int c = cmp_folded(la->name, lb->name);
    if (c != 0) return c;
    return strcmp(la->tag, lb->tag);
}

static int64_t stat_mtime_ns(const struct stat *st)
{
#ifdef __APPLE__
    return (int64_t)st->st_mtimespec.tv_sec * 1000000000LL + st->st_mtimespec.tv_nsec;
#else
    return (int64_t)st->st_mtim.tv_sec * 1000000000LL + st->st_mtim.tv_nsec;
#endif
}

static int cache_lookup(const char *path, int64_t mtime_ns, off_t size, LangInfo *out)
{
    for (size_t i = 0; i < list_cache_n; i++) {
        if (!strcmp(list_cache[i].path, path)) {
            if (list_cache[i].mtime_ns == mtime_ns && list_cache[i].size == size) {
                *out = list_cache[i].info;
                return 1;
            }
            return 0;
        }
    }
    return 0;
}

static void cache_store(const char *path, int64_t mtime_ns, off_t size, const LangInfo *info)
{
    for (size_t i = 0; i < list_cache_n; i++) {
        if (!strcmp(list_cache[i].path, path)) {
            list_cache[i].mtime_ns = mtime_ns;
            list_cache[i].size = size;
            list_cache[i].info = *info;
            return;
        }
    }
    if (list_cache_n == list_cache_cap) {
        size_t cap = list_cache_cap ? list_cache_cap * 2 : 16;
        CachedLang *p = realloc(list_cache, cap * sizeof *p);
        if (!p) return;
        list_cache = p;
        list_cache_cap = cap;
    }
    CachedLang *c = &list_cache[list_cache_n++];
    snprintf(c->path, sizeof c->path, "%s", path);
    c->mtime_ns = mtime_ns;
    c->size = size;
    c->info = *info;
}

static void cache_evict(const char *path)
{
    for (size_t i = 0; i < list_cache_n; i++) {
        if (!strcmp(list_cache[i].path, path)) {
            list_cache[i] = list_cache[--list_cache_n];
            return;
        }
    }
}

/* Whether two tags are of one language: "pt-BR" and "pt-PT" */
static int same_language(const char *a, const char *b)
{
    size_t n = strcspn(a, "-_");
    return n && n == strcspn(b, "-_") && !strncasecmp(a, b, n);
}

static int list_files(const char *locales_dir, int all, const char *picked, const char *tv, LangInfo **out_list, int *out_count)
{
    if (!out_list || !out_count) return -1;
    *out_list = NULL;
    *out_count = 0;

    int cap = 16, count = 0;
    LangInfo *list = malloc((size_t)cap * sizeof *list);
    if (!list) return -1;

    LangInfo en = { "en", "English", "checked", "en-US" };
    list[count++] = en;

    DIR *d = (locales_dir && *locales_dir) ? opendir(locales_dir) : NULL;
    if (d) {
        struct dirent *de;
        while ((de = readdir(d)) != NULL) {
            size_t nlen = strlen(de->d_name);
            if (nlen <= 5 || strcmp(de->d_name + nlen - 5, ".json") != 0) continue;
            if (!strcmp(de->d_name, "en.json")) continue;
            if (!all) {
                char tag[16];
                if (nlen - 5 >= sizeof tag) continue;
                snprintf(tag, sizeof tag, "%.*s", (int)(nlen - 5), de->d_name);
                if (!(picked && !strcmp(tag, picked)) && !(tv && same_language(tag, tv))) continue;
            }
            char full[1024];
            int fn = snprintf(full, sizeof full, "%s/%s", locales_dir, de->d_name);
            if (fn < 0 || (size_t)fn >= sizeof full) continue;

            struct stat st;
            if (stat(full, &st) < 0 || !S_ISREG(st.st_mode)) {
                cache_evict(full);
                continue;
            }
            int64_t mns = stat_mtime_ns(&st);
            LangInfo info;
            if (!cache_lookup(full, mns, st.st_size, &info)) {
                if (lang_read_meta(full, &info) < 0) {
                    cache_evict(full);
                    continue;
                }
                cache_store(full, mns, st.st_size, &info);
            }
            if (count == cap) {
                cap *= 2;
                LangInfo *grown = realloc(list, (size_t)cap * sizeof *list);
                if (!grown) { closedir(d); free(list); return -1; }
                list = grown;
            }
            list[count++] = info;
        }
        closedir(d);
    }

    qsort(list, (size_t)count, sizeof *list, cmp_lang_info);
    *out_list = list;
    *out_count = count;
    return 0;
}

int lang_list(const char *locales_dir, LangInfo **out_list, int *out_count)
{
    return list_files(locales_dir, 1, NULL, NULL, out_list, out_count);
}

int lang_list_for(const char *locales_dir, const char *picked, const char *tv, LangInfo **out_list, int *out_count)
{
    return list_files(locales_dir, 0, picked, tv ? tv + strspn(tv, "-_") : NULL, out_list, out_count);
}

/* ------------------------------------------------------------------ TV language matching */

const LangInfo *lang_for_tv(const char *tv, const LangInfo *list, int count)
{
    if (!tv || !*tv || !list || count <= 0) return NULL;

    char parts[8][32];
    int nparts = 0;
    const char *p = tv;
    while (*p && nparts < 8) {
        while (*p == '-' || *p == '_') p++;
        if (!*p) break;
        size_t len = 0;
        while (*p && *p != '-' && *p != '_') {
            if (len + 1 < sizeof parts[0]) parts[nparts][len++] = (char)tolower((unsigned char)*p);
            p++;
        }
        parts[nparts][len] = '\0';
        nparts++;
    }
    if (nparts == 0) return NULL;

    /* Joined normalized form, e.g. "pt-br" */
    char joined[sizeof parts] = ""; /* (a part's own end leaves room for its "-") */
    for (int i = 0; i < nparts; i++) {
        if (i) strcat(joined, "-");
        strcat(joined, parts[i]);
    }

    for (int i = 0; i < count; i++) {
        if (!strcasecmp(list[i].tag, joined)) return &list[i];
    }

    if (!strcmp(parts[0], "zh")) {
        int has_hant = 0, has_hans = 0, has_trad_reg = 0;
        for (int i = 1; i < nparts; i++) {
            if (!strcmp(parts[i], "hant")) has_hant = 1;
            else if (!strcmp(parts[i], "hans")) has_hans = 1;
            else if (!strcmp(parts[i], "tw") || !strcmp(parts[i], "hk") || !strcmp(parts[i], "mo"))
                has_trad_reg = 1;
        }
        const char *want = (has_hant || (!has_hans && has_trad_reg)) ? "zh-hant" : "zh-hans";
        for (int i = 0; i < count; i++) {
            if (!strcasecmp(list[i].tag, want)) return &list[i];
        }
        return NULL;
    }

    const LangInfo *exact_base = NULL, *region_match = NULL, *first_match = NULL;
    size_t blen = strlen(parts[0]);
    for (int i = 0; i < count; i++) {
        char lt[16];
        size_t j = 0;
        for (; list[i].tag[j] && j + 1 < sizeof lt; j++)
            lt[j] = (char)tolower((unsigned char)list[i].tag[j]);
        lt[j] = '\0';

        const char *dash = strchr(lt, '-');
        size_t prefix_len = dash ? (size_t)(dash - lt) : j;
        if (prefix_len != blen || memcmp(lt, parts[0], blen) != 0) continue;

        if (!first_match) first_match = &list[i];
        if (!dash && !exact_base) exact_base = &list[i];
        if (dash && !region_match) {
            const char *sub = dash + 1;
            const char *dash2 = strchr(sub, '-');
            size_t sub_len = dash2 ? (size_t)(dash2 - sub) : strlen(sub);
            for (int k = 1; k < nparts; k++) {
                if (strlen(parts[k]) == sub_len && memcmp(parts[k], sub, sub_len) == 0) {
                    region_match = &list[i];
                    break;
                }
            }
        }
    }
    if (exact_base) return exact_base;
    if (region_match) return region_match;
    return first_match;
}

const char *lang_choose(const char *picked, const char *tv, const LangInfo *list, int count)
{
    if (picked) {
        if (!strcmp(picked, "en")) return "en";
        for (int i = 0; i < count; i++) {
            if (!strcmp(list[i].tag, picked)) return list[i].tag;
        }
    }
    const LangInfo *f = lang_for_tv(tv, list, count);
    return (f && !strcmp(f->status, "checked")) ? f->tag : "en";
}

const LangInfo *lang_offer(const char *picked, const char *tv, const LangInfo *list, int count, int offered)
{
    if (offered || (picked && picked[0] && strcmp(picked, "auto") != 0)) return NULL;
    const LangInfo *f = lang_for_tv(tv, list, count);
    return (f && !strcmp(f->status, "draft")) ? f : NULL;
}

/* ------------------------------------------------------------------ JS/QML text extraction */

static int is_ident_char(unsigned char c)
{
    return isalnum(c) || c == '_' || c == '$';
}

static ssize_t find_closing(const char *src, size_t len, size_t from)
{
    char open = src[from];
    int in_set = 0;
    for (size_t i = from + 1; i < len; i++) {
        char c = src[i];
        if (c == '\\') { i++; continue; }
        if (c == '\n' && open != '`') return -1;
        if (open == '/' && (c == '[' || c == ']')) in_set = (c == '[');
        else if (c == open && !in_set) return (ssize_t)i;
    }
    return -1;
}

static int regex_starts(const char *out, size_t len)
{
    while (len > 0 && isspace((unsigned char)out[len - 1])) len--;
    if (len == 0) return 1;
    char last = out[len - 1];
    if (strchr("(,=:[!&|?{};+-*%<>~^", last)) return 1;
    static const char *const KW[] = { "return", "typeof", "case", "in", "of", "void", "delete", "throw" };
    for (size_t k = 0; k < sizeof KW / sizeof KW[0]; k++) {
        size_t kwlen = strlen(KW[k]);
        if (len >= kwlen && memcmp(out + len - kwlen, KW[k], kwlen) == 0) {
            if (len == kwlen || (!is_ident_char((unsigned char)out[len - kwlen - 1]) && out[len - kwlen - 1] != '.'))
                return 1;
        }
    }
    return 0;
}

static char *uncommented(const char *src)
{
    size_t len = strlen(src);
    StrBuf out;
    sb_init(&out);
    for (size_t i = 0; i < len; i++) {
        char c = src[i];
        char next = (i + 1 < len) ? src[i + 1] : '\0';
        if (c == '/' && next == '/') {
            const char *nl = memchr(src + i, '\n', len - i);
            i = nl ? (size_t)(nl - src) - 1 : len - 1;
        } else if (c == '/' && next == '*') {
            const char *end = strstr(src + i + 2, "*/");
            i = end ? (size_t)(end - src) + 1 : len - 1;
            sb_putc(&out, ' ');
        } else if (c == '"' || c == '\'' || c == '`' || (c == '/' && regex_starts(out.data ? out.data : "", out.len))) {
            ssize_t end = find_closing(src, len, i);
            if (end < 0) {
                sb_putc(&out, c);
            } else {
                sb_append(&out, src + i, (size_t)end - i + 1);
                i = (size_t)end;
            }
        } else {
            sb_putc(&out, c);
        }
    }
    return sb_take(&out);
}

static char *first_argument(const char *src, size_t len, size_t from)
{
    StrBuf out;
    sb_init(&out);
    int depth = 0;
    for (size_t i = from; i < len; i++) {
        char c = src[i];
        if (c == '"' || c == '\'' || c == '`') {
            size_t start = i;
            for (i++; i < len && src[i] != c; i++) {
                if (src[i] == '\\' && i + 1 < len) i++;
            }
            if (depth == 0) sb_append(&out, src + start, (i < len ? i + 1 : len) - start);
        } else if (c == '(' || c == '[' || c == '{') {
            depth++;
        } else if (c == ')' || c == ']' || c == '}') {
            if (depth == 0) break;
            depth--;
        } else if (c == ',' && depth == 0) {
            break;
        } else if (depth == 0) {
            sb_putc(&out, c);
        }
    }
    return sb_take(&out);
}

static void sb_append_utf8(StrBuf *sb, uint32_t cp)
{
    if (cp < 0x80) {
        sb_putc(sb, (char)cp);
    } else if (cp < 0x800) {
        sb_putc(sb, (char)(0xC0 | (cp >> 6)));
        sb_putc(sb, (char)(0x80 | (cp & 0x3F)));
    } else if (cp < 0x10000) {
        sb_putc(sb, (char)(0xE0 | (cp >> 12)));
        sb_putc(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_putc(sb, (char)(0x80 | (cp & 0x3F)));
    } else {
        sb_putc(sb, (char)(0xF0 | (cp >> 18)));
        sb_putc(sb, (char)(0x80 | ((cp >> 12) & 0x3F)));
        sb_putc(sb, (char)(0x80 | ((cp >> 6) & 0x3F)));
        sb_putc(sb, (char)(0x80 | (cp & 0x3F)));
    }
}

static void decode_js_literal(const char *s, size_t len, StrBuf *out)
{
    /* s points inside quotes (excluding opening/closing quote) */
    for (size_t i = 0; i < len; i++) {
        if (s[i] == '\\' && i + 1 < len) {
            char e = s[++i];
            if (e == 'u' && i + 4 < len) {
                int h0 = hex_digit(s[i + 1]), h1 = hex_digit(s[i + 2]),
                    h2 = hex_digit(s[i + 3]), h3 = hex_digit(s[i + 4]);
                if (h0 >= 0 && h1 >= 0 && h2 >= 0 && h3 >= 0) {
                    uint32_t cp = (uint32_t)((h0 << 12) | (h1 << 8) | (h2 << 4) | h3);
                    i += 4;
                    /* a pair of surrogates is one character */
                    if (cp >= 0xD800 && cp < 0xDC00 && i + 6 < len && s[i + 1] == '\\' && s[i + 2] == 'u') {
                        uint32_t low = 0;
                        int k = 0;
                        for (; k < 4 && hex_digit(s[i + 3 + k]) >= 0; k++) low = low << 4 | (uint32_t)hex_digit(s[i + 3 + k]);
                        if (k == 4 && low >= 0xDC00 && low < 0xE000) {
                            cp = 0x10000 + ((cp - 0xD800) << 10) + (low - 0xDC00);
                            i += 6;
                        }
                    }
                    sb_append_utf8(out, cp);
                    continue;
                }
            } else if (e == 'x' && i + 2 < len) {
                int h0 = hex_digit(s[i + 1]), h1 = hex_digit(s[i + 2]);
                if (h0 >= 0 && h1 >= 0) {
                    sb_append_utf8(out, (uint32_t)((h0 << 4) | h1));
                    i += 2;
                    continue;
                }
            } else if (e == 'n') {
                sb_putc(out, '\n');
                continue;
            } else if (e == 't') {
                sb_putc(out, '\t');
                continue;
            }
            sb_putc(out, e);
        } else {
            sb_putc(out, s[i]);
        }
    }
}

static int add_unique_text(char ***list, int *count, int *cap, const char *text)
{
    for (int i = 0; i < *count; i++) {
        if (!strcmp((*list)[i], text)) return 0;
    }
    if (*count == *cap) {
        int ncap = *cap ? *cap * 2 : 16;
        char **p = realloc(*list, (size_t)ncap * sizeof *p);
        if (!p) return -1;
        *list = p;
        *cap = ncap;
    }
    char *copy = strdup(text);
    if (!copy) return -1;
    (*list)[(*count)++] = copy;
    return 0;
}

static void extract_literals(const char *arg, char ***list, int *count, int *cap)
{
    size_t len = strlen(arg);
    /* Check if arg is purely string literals joined by '+' */
    int joined_ok = 1;
    int saw_lit = 0;
    size_t pos = 0;
    while (pos < len) {
        while (pos < len && isspace((unsigned char)arg[pos])) pos++;
        if (pos >= len) break;
        if (saw_lit) {
            if (arg[pos] != '+') { joined_ok = 0; break; }
            pos++;
            while (pos < len && isspace((unsigned char)arg[pos])) pos++;
            if (pos >= len) { joined_ok = 0; break; }
        }
        if (arg[pos] != '"' && arg[pos] != '\'') { joined_ok = 0; break; }
        char q = arg[pos++];
        int closed = 0;
        while (pos < len) {
            if (arg[pos] == '\\' && pos + 1 < len) { pos += 2; continue; }
            if (arg[pos] == '\n') break;
            if (arg[pos] == q) { pos++; closed = 1; break; }
            pos++;
        }
        if (!closed) { joined_ok = 0; break; }
        saw_lit = 1;
    }
    if (!saw_lit) joined_ok = 0;

    if (joined_ok) {
        StrBuf sb;
        sb_init(&sb);
        for (size_t i = 0; i < len; i++) {
            if (arg[i] == '"' || arg[i] == '\'') {
                char q = arg[i++];
                size_t start = i;
                while (i < len && arg[i] != q) {
                    if (arg[i] == '\\' && i + 1 < len) i++;
                    i++;
                }
                decode_js_literal(arg + start, i - start, &sb);
            }
        }
        char *s = sb_take(&sb);
        if (s) {
            add_unique_text(list, count, cap, s);
            free(s);
        }
        return;
    }

    for (size_t i = 0; i < len; i++) {
        if (arg[i] != '"' && arg[i] != '\'') continue;
        char q = arg[i];
        size_t j = i + 1;
        int closed = 0;
        while (j < len) {
            if (arg[j] == '\\' && j + 1 < len) { j += 2; continue; }
            if (arg[j] == '\n') break;
            if (arg[j] == q) { closed = 1; break; }
            j++;
        }
        if (!closed) continue;
        StrBuf sb;
        sb_init(&sb);
        decode_js_literal(arg + i + 1, j - (i + 1), &sb);
        char *s = sb_take(&sb);
        if (s) {
            add_unique_text(list, count, cap, s);
            free(s);
        }
        i = j;
    }
}

int lang_texts_in(const char *source, const char *const *funcs, int nfuncs,
                  char ***out_texts, int *out_count)
{
    if (!source || !funcs || nfuncs <= 0 || !out_texts || !out_count) return -1;
    *out_texts = NULL;
    *out_count = 0;

    char *clean = uncommented(source);
    if (!clean) return -1;
    size_t len = strlen(clean);

    char **list = NULL;
    int count = 0, cap = 0;

    for (size_t i = 0; i < len; i++) {
        for (int f = 0; f < nfuncs; f++) {
            size_t flen = strlen(funcs[f]);
            if (i + flen + 1 > len) continue;
            if (clean[i + flen] != '(') continue;
            if (memcmp(clean + i, funcs[f], flen) != 0) continue;
            if (i > 0 && is_ident_char((unsigned char)clean[i - 1])) continue;
            char *arg = first_argument(clean, len, i + flen + 1);
            if (arg) {
                extract_literals(arg, &list, &count, &cap);
                free(arg);
            }
            i += flen;
            break;
        }
    }

    free(clean);
    *out_texts = list;
    *out_count = count;
    return 0;
}

static int cmp_str_ptr(const void *a, const void *b)
{
    return strcmp(*(const char *const *)a, *(const char *const *)b);
}

int lang_qml_texts(const char *qml_dir, char ***out_texts, int *out_count)
{
    if (!qml_dir || !out_texts || !out_count) return -1;
    *out_texts = NULL;
    *out_count = 0;

    DIR *d = opendir(qml_dir);
    if (!d) return -1;

    char **files = NULL;
    int nfiles = 0, fcap = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        if (n <= 4 || strcmp(de->d_name + n - 4, ".qml") != 0) continue;
        if (nfiles == fcap) {
            fcap = fcap ? fcap * 2 : 16;
            char **p = realloc(files, (size_t)fcap * sizeof *p);
            if (!p) { closedir(d); lang_free_texts(files, nfiles); return -1; }
            files = p;
        }
        files[nfiles++] = strdup(de->d_name);
    }
    closedir(d);
    if (nfiles > 1) qsort(files, (size_t)nfiles, sizeof *files, cmp_str_ptr);

    const char *funcs[1] = { "tr" };
    char **all = NULL;
    int count = 0, cap = 0;
    for (int i = 0; i < nfiles; i++) {
        char path[2048];
        snprintf(path, sizeof path, "%s/%s", qml_dir, files[i]);
        char *src = read_file_all(path, 2 * 1024 * 1024, NULL);
        if (!src) continue;
        char **sub = NULL;
        int nsub = 0;
        if (lang_texts_in(src, funcs, 1, &sub, &nsub) == 0) {
            for (int j = 0; j < nsub; j++) add_unique_text(&all, &count, &cap, sub[j]);
            lang_free_texts(sub, nsub);
        }
        free(src);
    }
    lang_free_texts(files, nfiles);

    *out_texts = all;
    *out_count = count;
    return 0;
}

void lang_free_texts(char **texts, int count)
{
    if (!texts) return;
    for (int i = 0; i < count; i++) free(texts[i]);
    free(texts);
}

cJSON *lang_words_json(const char *const *texts, int count)
{
    if (!active_tree) return NULL; /* English: none; a language with none of these still gives an object */
    cJSON *obj = cJSON_CreateObject();
    if (!obj) return NULL;
    for (int i = 0; i < count; i++) {
        if (!texts[i]) continue;
        Entry key = { .english = texts[i] };
        Entry *e = bsearch(&key, active_table, (size_t)active_count, sizeof *active_table, by_english);
        if (e) cJSON_AddStringToObject(obj, texts[i], e->text);
    }
    return obj;
}

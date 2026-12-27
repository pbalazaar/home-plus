/* Home+ native service: localization.
 * Every user-facing text is looked up by its English key: tr("..."), tn("..."), problem("...", ...).
 * tools/locales.mjs extracts those three identifiers from service/src C sources. */
#ifndef HOMEPLUS_SVC_LANG_H
#define HOMEPLUS_SVC_LANG_H

#include <stddef.h>

#include "cJSON.h"

#define LANG_MAX_FILE  (512 * 1024)
#define LANG_MAX_TEXT  2000
#define LANG_MAX_SPECS 8

typedef struct {
    char tag[16];
    char name[256]; /* (a longer one gives way to the tag: nothing is cut to fit) */
    char status[16]; /* "checked" or "draft" */
    char tmdb[16];   /* e.g. "de-DE" or "en-US" */
} LangInfo;

typedef struct LangProblem LangProblem;

/* Format validation matching native/src/lang.c and test/fixtures/placeholders.json. */
int lang_specs_valid(const char *text);
int lang_same_format(const char *english, const char *translation);

/* Active language control. lang_use(tag, dir) returns 1 on success, 0 on failure
 * (and resets active language to "en"). */
int lang_use(const char *tag, const char *locales_dir);
void lang_clear(void);
const char *lang_tag(void);
const char *lang_tmdb(void);

/* Translate an English literal. Returns active translation or english unchanged.
 * format_arg(1) preserves compile-time printf checks when passed to snprintf/lang_fmt_dup. */
const char *tr(const char *english) __attribute__((format_arg(1)));

/* Marks a text kept in a table for tools/locales.mjs; looked up via tr() when displayed. */
#define tn(english) english

/* Formats into a newly malloc'd string (caller frees). Pass tr("...") as fmt. */
char *lang_fmt_dup(const char *fmt, ...) __attribute__((format(printf, 1, 2)));

/* Localized error object: keeps English message for logs AND stores typed %s/%d args
 * so lang_shown(p) formats in whichever language is active when displayed. */
LangProblem *problem(const char *english, ...) __attribute__((format(printf, 1, 2)));
/* Wraps a plain error string (e.g. from webOS or tn()); lang_shown looks up tr(msg). */
LangProblem *problem_raw(const char *msg);
void problem_free(LangProblem *p);
const char *problem_message(const LangProblem *p);
/* Returns newly malloc'd localized message (caller frees), or NULL if p == NULL. */
char *lang_shown(const LangProblem *p);
/* Convenience: returns malloc'd tr(msg), or NULL if msg == NULL. */
char *lang_shown_str(const char *msg);

/* Locale file metadata & directory listing (mtime+size cached, includes English,
 * sorted by accent-folded lowercase name then tag). Caller frees *out_list. */
int lang_read_meta(const char *path, LangInfo *out);
int lang_list(const char *locales_dir, LangInfo **out_list, int *out_count);
/* Those lang_choose() may answer with for this pick and this TV, and English: no other file is read. */
int lang_list_for(const char *locales_dir, const char *picked, const char *tv, LangInfo **out_list, int *out_count);
void lang_reset_list_cache(void);

/* TV menu language matching & draft offering. */
const LangInfo *lang_for_tv(const char *tv, const LangInfo *list, int count);
/* Returns tag string inside list or "en". */
const char *lang_choose(const char *picked, const char *tv, const LangInfo *list, int count);
const LangInfo *lang_offer(const char *picked, const char *tv, const LangInfo *list, int count, int offered);

/* JS/QML source text extraction (for overlay QML "words" payload). */
int lang_texts_in(const char *source, const char *const *funcs, int nfuncs,
                  char ***out_texts, int *out_count);
int lang_qml_texts(const char *qml_dir, char ***out_texts, int *out_count);
void lang_free_texts(char **texts, int count);
/* Returns NULL when English is active, else a cJSON object {english: translation}. */
cJSON *lang_words_json(const char *const *texts, int count);

#endif /* HOMEPLUS_SVC_LANG_H */

/* Home+ native: its texts in another language. The English text is the key: T("Home Button") gives that
 * text in the language in use, or the English itself where the language has none. A language is one file,
 * assets/locales/<tag>.json: {"name", "status", "strings": {English: translation}}. Which one is in use the
 * service decides, and writes its tag to a file beside its token (docs/plans/2026-12-09-ui-languages-design.md).
 * No home.h here: a test or a tool links it alone. For the main thread only. */
#ifndef HOMEPLUS_LANG_H
#define HOMEPLUS_LANG_H

/* The text in the language in use, else the one given. The compiler goes on checking a format's arguments
 * against the English. */
const char *T(const char *english) __attribute__((format_arg(1)));

/* Marks a text kept in a table or a macro, for tools/locales.mjs. It's looked up where it's drawn:
 * T(CATS[i].name). */
#define TN(english) english

/* Reads a language's file and uses it. An entry that's empty, too long, or whose placeholders aren't its
 * English's is left out: that text stays English. Returns how many it took, or -1 for a file it can't use
 * (the language in use stays as it was). */
int lang_load(const char *path);
/* Back to English. */
void lang_clear(void);

/* At start-up: uses the language the service last wrote. base is the app's folder, ending in its slash.
 * Returns as lang_load does, 0 for English. */
int lang_start(const char *base);
/* The tag in use: "en", or the file's. */
const char *lang_tag(void);
/* While Home+ runs: uses the language a tag names ("en": English), its file in the folder lang_start found.
 * Returns 1 if the texts changed, 0 if that's the language in use or its file can't be used (the one in use
 * stays). */
int lang_use(const char *tag);
/* 1 the first time it's asked after the texts changed (seen: the asker's own note, 0 at first). Something that
 * keeps a text it made lets it go then, and makes it again in the language now in use. */
int lang_stale(unsigned *seen);

/* 1 if a translation may stand in for its English as a printf format: the same conversions in the same
 * order, or every one numbered ("%2$s") with each number used. lang_load's rule, here for the tests. */
int lang_same_format(const char *english, const char *translation);

#endif

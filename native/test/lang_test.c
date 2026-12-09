/* Home+ native: lang.c. A text is looked up by its English and stays English where the language has none; a
 * language's file is read as somebody else's text (too big, broken, or an entry whose placeholders differ:
 * left out); and the placeholder rule agrees with the service's, on the list both are tested with
 * (test/fixtures/placeholders.json, given as the first argument). `make -C native test` builds and runs it. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "cJSON.h"
#include "lang.h"

static int failures;
static char dir[64];

static void expect(int ok, const char *what)
{
    if (ok) return;
    failures++;
    printf("  FAIL: %s\n", what);
}

static void same(const char *got, const char *want, const char *what)
{
    if (got && !strcmp(got, want)) return;
    failures++;
    printf("  FAIL: %s: \"%s\", not \"%s\"\n", what, got ? got : "(null)", want);
}

static const char *file(const char *name, const char *text)
{
    static char path[128];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "wb");
    if (!f || fputs(text, f) < 0 || fclose(f)) {
        printf("can't write %s\n", path);
        exit(2);
    }
    return path;
}

static char *slurp(const char *path)
{
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    char *buf = malloc(1 << 20);
    size_t n = fread(buf, 1, (1 << 20) - 1, f);
    fclose(f);
    buf[n] = 0;
    return buf;
}

int main(int argc, char **argv)
{
    snprintf(dir, sizeof dir, "/tmp/homeplus-lang-test-XXXXXX");
    if (!mkdtemp(dir)) return 2;

    /* no language: a text is itself, the very same pointer */
    const char *home = "Home Button";
    expect(T(home) == home && T(NULL) == NULL, "with no language a text comes back as it went in");
    same(lang_tag(), "en", "the tag with no language");

    /* a language's file: what it has is used, what it lacks or gets wrong stays English */
    char big[2100];
    memset(big, 'a', sizeof big - 1);
    big[sizeof big - 1] = 0;
    char json[4096];
    snprintf(json, sizeof json,
             "{\"name\":\"Deutsch\",\"status\":\"draft\",\"strings\":{"
             "\"Home Button\":\"Home-Taste\","
             "\"Sign Out of %%s?\":\"Von %%s abmelden?\","
             "\"%%s  \\u00b7  %%d min left\":\"noch %%2$d Min.  \\u00b7  %%1$s\","
             "\"Remove %%s?\":\"Entfernen?\","
             "\"Sounds\":\"\","
             "\"Clock\":7,"
             "\"\":\"nothing\","
             "\"About\":\"%s\","
             "\"Off\":\"Aus\"}}",
             big);
    expect(lang_load(file("de.json", json)) == 4, "four of the nine entries are good");
    same(lang_tag(), "de", "the tag is the file's name");
    same(T("Home Button"), "Home-Taste", "a text the language has");
    same(T("Off"), "Aus", "another, last in the file");
    same(T("Sign Out of %s?"), "Von %s abmelden?", "a format");
    same(T("Remove %s?"), "Remove %s?", "a translation without its English's placeholder");
    same(T("Sounds"), "Sounds", "an empty translation");
    same(T("Clock"), "Clock", "a translation that isn't text");
    same(T(""), "", "an empty text");
    same(T("About"), "About", "a translation over the longest allowed");
    same(T("On"), "On", "a text the language lacks");
    char out[64];
    snprintf(out, sizeof out, T("%s  ·  %d min left"), "Dune", 42);
    same(out, "noch 42 Min.  ·  Dune", "numbered placeholders, filled in the translation's order");

    /* a file that can't be used leaves the language as it was */
    expect(lang_load(file("fr.json", "{\"name\":\"Fran\\u00e7ais\",\"strings\":[")) == -1, "broken JSON is refused");
    expect(lang_load(file("it.json", "{\"name\":\"Italiano\"}")) == -1, "a file without strings is refused");
    expect(lang_load(file("es.json", "[]")) == -1, "a file that isn't an object is refused");
    expect(lang_load("/nonexistent/sv.json") == -1, "a missing file is refused");
    expect(lang_load(file("no tag.json", "{\"strings\":{\"On\":\"An\"}}")) == -1, "a name that isn't a tag is refused");
    char *huge = malloc(600 * 1024);
    memset(huge, ' ', 600 * 1024 - 1);
    huge[600 * 1024 - 1] = 0;
    memcpy(huge, "{\"strings\":{\"On\":\"An\"}}", 23);
    expect(lang_load(file("nl.json", huge)) == -1, "a file over the size allowed is refused");
    free(huge);
    same(T("Home Button"), "Home-Taste", "after files it refused, the language in use stays");
    same(lang_tag(), "de", "and its tag");

    lang_clear();
    same(T("Home Button"), "Home Button", "back to English");
    same(lang_tag(), "en", "and to its tag");

    /* start-up: the tag the service wrote names the file */
    char tagfile[128];
    snprintf(tagfile, sizeof tagfile, "%s/language", dir);
    setenv("HOMEPLUS_LANGUAGE_FILE", tagfile, 1);
    setenv("HOMEPLUS_LOCALES_DIR", dir, 1);
    file("language", "de\n");
    expect(lang_start("/nowhere/") == 4, "start-up reads the language the service wrote");
    same(T("Off"), "Aus", "and uses it");
    lang_clear();
    file("language", "en\n");
    expect(lang_start("/nowhere/") == 0 && !strcmp(T("Off"), "Off"), "\"en\" is no file: English");
    file("language", "../de\n");
    expect(lang_start("/nowhere/") == 0 && !strcmp(T("Off"), "Off"), "a tag that names another folder is English");
    file("language", "a-very-long-tag-nobody-uses\n");
    expect(lang_start("/nowhere/") == 0, "a tag longer than any is English");
    file("language", "pl\n");
    expect(lang_start("/nowhere/") == -1 && !strcmp(T("Off"), "Off"), "a language with no file is English");
    unlink(tagfile);
    expect(lang_start("/nowhere/") == 0, "no file from the service: English");
    /* ...and without the stand-ins, they're in the app's folder */
    unsetenv("HOMEPLUS_LANGUAGE_FILE");
    unsetenv("HOMEPLUS_LOCALES_DIR");
    char base[128], locales[256];
    snprintf(base, sizeof base, "%s/", dir);
    snprintf(locales, sizeof locales, "mkdir -p %s/assets/locales && cp %s/de.json %s/assets/locales/", dir, dir, dir);
    if (system(locales)) return 2;
    file("language", "de");
    expect(lang_start(base) == 4, "start-up looks in the app's folder");

    /* another language while Home+ runs: by its tag, in the folder start-up found */
    unsigned seen = 0;
    expect(lang_stale(&seen) && !lang_stale(&seen), "a text kept since another language is made again, once");
    expect(!lang_use("de") && !lang_stale(&seen), "the language in use already: nothing changes");
    expect(lang_use("en") && !strcmp(T("Off"), "Off") && !strcmp(lang_tag(), "en"), "English, by its tag");
    expect(lang_stale(&seen) && !lang_use("en"), "what was made in German is made again; English again changes nothing");
    expect(lang_use("de") && !strcmp(T("Off"), "Aus"), "German again, from the app's folder");
    expect(!lang_use("pl") && !strcmp(T("Off"), "Aus"), "a language with no file: the one in use stays");
    expect(!lang_use("../de") && !lang_use("") && !lang_use(NULL), "and so does a tag that isn't one");
    lang_clear();

    /* the placeholder rule, on the list the service's is tested with */
    char *list = argc > 1 ? slurp(argv[1]) : NULL;
    cJSON *cases = list ? cJSON_Parse(list) : NULL;
    int n = 0;
    for (cJSON *c = cases ? cases->child : NULL; c; c = c->next, n++) {
        const char *english = cJSON_GetObjectItemCaseSensitive(c, "english")->valuestring;
        const char *translation = cJSON_GetObjectItemCaseSensitive(c, "translation")->valuestring;
        int want = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(c, "ok"));
        if (lang_same_format(english, translation) == want) continue;
        failures++;
        printf("  FAIL: \"%s\" for \"%s\" should be %s (%s)\n", translation, english, want ? "taken" : "refused",
               cJSON_GetObjectItemCaseSensitive(c, "why")->valuestring);
    }
    expect(n >= 30, "the list of placeholder cases was read (give its path as the first argument)");
    cJSON_Delete(cases);
    free(list);

    char rm[96];
    snprintf(rm, sizeof rm, "rm -rf %s", dir);
    if (system(rm)) return 2;
    printf(failures ? "lang: %d failed\n" : "lang: all passed\n", failures);
    return failures != 0;
}

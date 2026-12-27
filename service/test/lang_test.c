/* Unit tests for service/src/lang.c: the languages' files, the texts, the TV's language, and placeholders.json */
#include "lang.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

#define SAME(got, want, msg) same((got), (want), (msg), __LINE__)

static void same(const char *got, const char *want, const char *msg, int line)
{
    CHECK(got != NULL && strcmp(got, want) == 0, "line %d: %s: got '%s', want '%s'", line, msg, got ? got : "(null)", want);
}

static void write_f(const char *dir, const char *name, const char *text)
{
    char p[512];
    snprintf(p, sizeof p, "%s/%s", dir, name);
    CHECK(write_file_atomic(p, text, strlen(text), 0644) == 0, "write %s", name);
}

static void test_placeholders_fixture(void)
{
    const char *candidates[] = {
        "../test/fixtures/placeholders.json",
        "test/fixtures/placeholders.json"
    };
    char *raw = NULL;
    for (int i = 0; i < 2 && !raw; i++) raw = read_file_all(candidates[i], 1024 * 1024, NULL);
    CHECK(raw != NULL, "loaded placeholders.json");
    if (!raw) return;

    cJSON *arr = cJSON_Parse(raw);
    free(raw);
    CHECK(cJSON_IsArray(arr) && cJSON_GetArraySize(arr) >= 30, "placeholders array");
    int n = cJSON_GetArraySize(arr);
    for (int i = 0; i < n; i++) {
        cJSON *it = cJSON_GetArrayItem(arr, i);
        const char *en = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "english"));
        const char *tx = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "translation"));
        int ok = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(it, "ok"));
        const char *why = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "why"));
        CHECK(lang_same_format(en, tx) == ok, "placeholder[%d] (%s): '%s' -> '%s'", i, why ? why : "", en, tx);
    }
    CHECK(lang_same_format("On", NULL) == 0, "NULL translation");
    cJSON_Delete(arr);
}

static void test_use_tr_problem(void)
{
    char dir[] = "/tmp/homeplus-lang-test-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");

    lang_clear();
    SAME(lang_tag(), "en", "default tag");
    SAME(lang_tmdb(), "en-US", "default tmdb");
    SAME(tr("Home Button"), "Home Button", "en lookup");
    SAME(tn("Picture Mode"), "Picture Mode", "tn");
    const char *one[] = { "Home Button" };
    CHECK(lang_words_json(one, 1) == NULL, "words NULL in English");
    char *en = lang_fmt_dup(tr("%s  ·  %d min left"), "Dune", 42);
    SAME(en, "Dune  ·  42 min left", "placeholders filled in English");
    free(en);
    en = lang_fmt_dup(tr("%d%% of %s"), 50, "it");
    SAME(en, "50% of it", "a percent sign of its own");
    free(en);
    SAME(tr("100% yours"), "100% yours", "a text with nothing to fill");
    CHECK(tr(NULL) == NULL, "no text");
    SAME(tr("toString"), "toString", "a text named as something every JS object has");

    char big[2005];
    memset(big, 'a', 2001);
    big[2001] = '\0';
    char de[4096];
    snprintf(de, sizeof de,
             "{\"name\":\"Deutsch\",\"status\":\"draft\",\"tmdb\":\"de-DE\",\"strings\":{"
             "\"Home Button\":\"Home-Taste\","
             "\"Sign Out of %%s?\":\"Von %%s abmelden?\","
             "\"%%s  \\u00b7  %%d min left\":\"noch %%2$d Min.  \\u00b7  %%1$s\","
             "\"Remove %%s?\":\"Entfernen?\","
             "\"Sounds\":\"\","
             "\"Clock\":7,"
             "\"\":\"nothing\","
             "\"About\":\"%s\","
             "\"constructor\":\"Konstruktor\","
             "\"Off\":\"Aus\"}}",
             big);
    write_f(dir, "de.json", de);
    CHECK(lang_use("de", dir) == 1, "use de");
    SAME(lang_tag(), "de", "tag de");
    SAME(lang_tmdb(), "de-DE", "tmdb de-DE");
    SAME(tr("Home Button"), "Home-Taste", "de Home Button");
    SAME(tr("Remove %s?"), "Remove %s?", "mismatched placeholder skipped");
    SAME(tr("Sounds"), "Sounds", "empty skipped");
    SAME(tr("Clock"), "Clock", "number skipped");
    SAME(tr("About"), "About", "over 2000B skipped");
    SAME(tr("On"), "On", "missing key");
    SAME(tr("constructor"), "Konstruktor", "a key like any other");
    SAME(tr("hasOwnProperty"), "hasOwnProperty", "and one the file lacks");
    SAME(tr(""), "", "the empty key is skipped");
    char read_path[512];
    snprintf(read_path, sizeof read_path, "%s/de.json", dir);
    LangInfo read;
    CHECK(lang_read_meta(read_path, &read) == 0, "de read");
    SAME(read.tag, "de", "its tag");
    SAME(read.name, "Deutsch", "its name");
    SAME(read.status, "draft", "its status");

    char *fmt = lang_fmt_dup(tr("%s  ·  %d min left"), "Dune", 42);
    SAME(fmt, "noch 42 Min.  ·  Dune", "numbered printf format");
    free(fmt);

    /* problem() + lazy re-translation on language change */
    LangProblem *p1 = problem("Sign Out of %s?", "Plex");
    SAME(problem_message(p1), "Sign Out of Plex?", "problem English message");
    char *s1 = lang_shown(p1);
    SAME(s1, "Von Plex abmelden?", "problem shown in de");
    free(s1);

    LangProblem *p2 = problem("%s  ·  %d min left", "Dune", 42);
    char *s2 = lang_shown(p2);
    SAME(s2, "noch 42 Min.  ·  Dune", "problem numbered args in de");
    free(s2);

    LangProblem *p3 = problem("100%% sure");
    SAME(problem_message(p3), "100% sure", "literal percent problem");
    LangProblem *p4 = problem("Off");
    char *s4 = lang_shown(p4);
    SAME(s4, "Aus", "0-arg problem translated");
    free(s4);
    problem_free(p4);

    LangProblem *pr = problem_raw(tn("Home Button"));
    char *sr = lang_shown(pr);
    SAME(sr, "Home-Taste", "problem_raw translated");
    free(sr);
    LangProblem *pr2 = problem_raw("ECONNREFUSED 10.0.0.2");
    char *sr2 = lang_shown(pr2);
    SAME(sr2, "ECONNREFUSED 10.0.0.2", "problem_raw unknown stays as-is");
    free(sr2);

    /* Switch back to English and verify lazy re-translation of existing problem! */
    CHECK(lang_use("en", dir) == 1, "back to en");
    s1 = lang_shown(p1);
    SAME(s1, "Sign Out of Plex?", "lazy re-translation back to en");
    free(s1);
    problem_free(p1);
    problem_free(p2);
    problem_free(p3);
    problem_free(pr);
    problem_free(pr2);
    CHECK(lang_shown(NULL) == NULL, "no problem, nothing shown");
    CHECK(lang_use("de", dir) == 1 && lang_use(NULL, dir) == 1, "no language named");
    SAME(lang_tag(), "en", "is English");

    /* words_json */
    CHECK(lang_use("de", dir) == 1, "re-enable de");
    const char *keys[] = { "Home Button", "On", "Off" };
    cJSON *w = lang_words_json(keys, 3);
    CHECK(w && cJSON_GetArraySize(w) == 2, "words has 2 entries");
    SAME(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(w, "Home Button")), "Home-Taste", "words Home Button");
    SAME(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(w, "Off")), "Aus", "words Off");
    cJSON_Delete(w);

    /* Invalid files / tags reset to English */
    write_f(dir, "fr.json", "{\"name\":\"Fr\",\"strings\":[");
    write_f(dir, "it.json", "{\"name\":\"Italiano\"}");
    write_f(dir, "es.json", "[]");
    write_f(dir, "ca.json", "{\"strings\":[\"On\"]}");
    char *huge = malloc(600 * 1024);
    memset(huge, ' ', 600 * 1024 - 1);
    huge[600 * 1024 - 1] = '\0';
    memcpy(huge, "{\"strings\":{\"On\":\"Aan\"}}", 24);
    write_f(dir, "nl.json", huge);
    free(huge);
    char sub[512];
    snprintf(sub, sizeof sub, "%s/inner", dir);
    CHECK(mkdir_p(sub, 0755) == 0, "mkdir inner");
    write_f(sub, "pl.json", "{\"strings\":{\"On\":\"Wł.\"}}");
    const char *unreadable[] = { "nl", "it" };
    for (size_t i = 0; i < 2; i++) {
        LangInfo info;
        snprintf(read_path, sizeof read_path, "%s/%s.json", dir, unreadable[i]);
        CHECK(lang_read_meta(read_path, &info) != 0, "%s can't be read", unreadable[i]);
    }

    const char *bad_tags[] = { "fr", "it", "es", "ca", "nl", "hu", "inner/pl", "../de", "de.json", "d",
                               "a-very-long-tag-nobody", "a-very-long-tag-nobody-uses", "de-" };
    for (size_t i = 0; i < sizeof bad_tags / sizeof bad_tags[0]; i++) {
        lang_use("de", dir);
        CHECK(lang_use(bad_tags[i], dir) == 0, "refused tag %s", bad_tags[i]);
        SAME(lang_tag(), "en", "reset to en after bad tag");
        SAME(tr("Home Button"), "Home Button", "English after it");
    }

    rm_rf(dir);
}

static void test_choose_and_offer(void)
{
    const LangInfo HAS[] = {
        { "de", "Deutsch", "checked", "de-DE" },
        { "it", "Italiano", "draft", "it-IT" },
        { "pt-BR", "Português (Brasil)", "checked", "pt-BR" },
        { "zh-Hans", "简体中文", "checked", "zh-CN" },
        { "zh-Hant", "繁體中文", "checked", "zh-TW" }
    };
    int N = (int)(sizeof HAS / sizeof HAS[0]);

    SAME(lang_choose("auto", "de-AT", HAS, N), "de", "de-AT -> de");
    SAME(lang_choose("auto", "pt-PT", HAS, N), "pt-BR", "pt-PT -> pt-BR");
    SAME(lang_choose("auto", "zh-TW", HAS, N), "zh-Hant", "zh-TW -> zh-Hant");
    SAME(lang_choose("auto", "zh-HK", HAS, N), "zh-Hant", "zh-HK -> zh-Hant");
    SAME(lang_choose("auto", "zh-MO", HAS, N), "zh-Hant", "zh-MO -> zh-Hant");
    SAME(lang_choose("auto", "zh-CN", HAS, N), "zh-Hans", "zh-CN -> zh-Hans");
    SAME(lang_choose("auto", "zh-SG", HAS, N), "zh-Hans", "zh-SG -> zh-Hans");
    SAME(lang_choose("auto", "zh-Hant-CN", HAS, N), "zh-Hant", "script before region");
    SAME(lang_choose("auto", "zh-Hans-TW", HAS, N), "zh-Hans", "hans before tw");
    SAME(lang_choose("auto", "zh", HAS, N), "zh-Hans", "zh -> zh-Hans");
    SAME(lang_choose("auto", "DE_de", HAS, N), "de", "underscore case");
    SAME(lang_choose("auto", "de", HAS, N), "de", "de alone");
    SAME(lang_choose("auto", "pt-BR", HAS, N), "pt-BR", "its own region");
    SAME(lang_choose("auto", "en-US", HAS, N), "en", "English");
    SAME(lang_choose("de", "nb-NO", HAS, N), "de", "picked, whatever the TV says");
    SAME(lang_choose("auto", "nb-NO", HAS, N), "en", "unknown -> en");
    SAME(lang_choose("auto", "it-IT", HAS, N), "en", "draft never auto");
    SAME(lang_choose("it", "de-DE", HAS, N), "it", "picked draft stays");
    SAME(lang_choose("en", "de-DE", HAS, N), "en", "picked en stays");
    SAME(lang_choose("fr", "de-DE", HAS, N), "de", "missing picked falls back to auto");

    const LangInfo *off = lang_offer("auto", "it-CH", HAS, N, 0);
    CHECK(off && !strcmp(off->tag, "it"), "offer draft it");
    CHECK(lang_offer("auto", "it-CH", HAS, N, 1) == NULL, "already offered");
    CHECK(lang_offer("en", "it-CH", HAS, N, 0) == NULL, "picked en no offer");
    CHECK(lang_offer("auto", "de-DE", HAS, N, 0) == NULL, "checked no offer");
}

static void test_list_and_texts(void)
{
    char dir[] = "/tmp/homeplus-lang-list-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    lang_reset_list_cache();

    write_f(dir, "de.json", "{\"name\":\"Deutsch\",\"status\":\"draft\",\"tmdb\":\"de-DE\",\"strings\":{}}");
    write_f(dir, "cs.json", "{\"name\":\"\\u010ce\\u0161tina\",\"status\":\"checked\",\"tmdb\":\"cs-CZ\",\"strings\":{}}");
    write_f(dir, "ca.json", "{\"name\":\"Catal\\u00e0\",\"tmdb\":\"catalan\",\"strings\":{}}");
    write_f(dir, "zh-Hant.json", "{\"name\":\"\\u7e41\\u9ad4\\u4e2d\\u6587\",\"strings\":{}}");
    write_f(dir, "fr.json", "{ broken");
    write_f(dir, "en.json", "{\"name\":\"Other\",\"strings\":{}}");
    write_f(dir, "x.json", "{\"name\":\"X\",\"strings\":{}}");
    write_f(dir, "notes.txt", "not a language");

    LangInfo *list = NULL;
    int count = 0;
    CHECK(lang_list(dir, &list, &count) == 0 && count == 5, "list count=%d", count);
    if (count == 5) {
        SAME(list[0].tag, "ca", "sort 0 ca (Català)");
        SAME(list[0].tmdb, "en-US", "invalid tmdb -> en-US");
        SAME(list[1].tag, "cs", "sort 1 cs (Čeština)");
        SAME(list[1].status, "checked", "cs checked");
        SAME(list[2].tag, "de", "sort 2 de");
        SAME(list[3].tag, "en", "sort 3 en");
        SAME(list[4].tag, "zh-Hant", "sort 4 zh-Hant");
        char got[512] = "";
        for (int i = 0; i < count; i++) {
            snprintf(got + strlen(got), sizeof got - strlen(got), "%s%s %s %s", i ? "; " : "", list[i].name,
                     list[i].status, list[i].tmdb);
        }
        SAME(got, "Català draft en-US; Čeština checked cs-CZ; Deutsch draft de-DE; English checked en-US; "
                  "繁體中文 draft en-US", "by their own names, English's as its own");
        SAME(lang_choose("auto", "cs-CZ", list, count), "cs", "of these, a checked one");
        SAME(lang_choose("auto", "en-GB", list, count), "en", "English from the list");
        SAME(lang_choose("en", "cs-CZ", list, count), "en", "picked");
    }
    free(list);
    CHECK(lang_use("de", dir) == 1, "use de");
    SAME(lang_tmdb(), "de-DE", "its TMDB tag");
    CHECK(lang_use("ca", dir) == 1, "use ca");
    SAME(lang_tmdb(), "en-US", "a tag that's none: English");
    CHECK(lang_use("de", dir) == 1 && lang_use("en", dir) == 1, "use en");
    SAME(lang_tmdb(), "en-US", "English");
    lang_clear();

    /* JS and QML sources: the texts they ask for, and none from comments, strings or regular expressions */
    const char *src =
        "const a = tr('Home Button');\n"
        "row(tr(\"Clock\"), tr(on ? 'On' : \"Off\"), tr(e.title));\n"
        "toast(tr('“%s” is in %s’s Continue Watching', name, 'Stremio'));\n"
        "const b = { title: tn('Picture Mode'), text: view.tr(\"Can\\'t do that\\nyet \\u00b7 sorry\") };\n"
        "const c = tr('One text ' +\n  \"over two lines\");\n"
        "const d = str('not a text') + tr(names['key']);\n"
        "// tr('Commented')\n"
        "/* tr(\"Block\") */ const e = s.replace(/https?:\\/\\//, '') + tr('After regex');\n"
        "const d = str('not a text') + filter('nor this') + tr(names['key']);\n"
        "function tr(english) { return english; }\n"
        "tr('Home Button');\n";
    const char *funcs[] = { "tr", "tn" };
    char **texts = NULL;
    int ntexts = 0;
    CHECK(lang_texts_in(src, funcs, 2, &texts, &ntexts) == 0, "texts_in");
    const char *want[] = {
        "Home Button", "Clock", "On", "Off", "“%s” is in %s’s Continue Watching", "Picture Mode",
        "Can't do that\nyet \xC2\xB7 sorry", "One text over two lines", "After regex"
    };
    CHECK(ntexts == 9, "ntexts=%d (want 9)", ntexts);
    for (int i = 0; i < ntexts && i < 9; i++) SAME(texts[i], want[i], "textsIn item");
    lang_free_texts(texts, ntexts);
    CHECK(lang_texts_in(src, funcs + 1, 1, &texts, &ntexts) == 0 && ntexts == 1, "tn alone: %d", ntexts);
    if (ntexts == 1) SAME(texts[0], "Picture Mode", "tn's own");
    lang_free_texts(texts, ntexts);

    /* QML texts on real native/qml */
    const char *qmldirs[] = { "../native/qml", "native/qml" };
    int qrc = -1;
    for (int i = 0; i < 2 && qrc < 0; i++) qrc = lang_qml_texts(qmldirs[i], &texts, &ntexts);
    CHECK(qrc == 0 && ntexts > 20, "real native/qml texts count=%d", ntexts);
    for (int i = 0; i < ntexts; i++) {
        for (int j = i + 1; j < ntexts; j++) CHECK(strcmp(texts[i], texts[j]), "each once: %s", texts[i]);
    }
    lang_free_texts(texts, ntexts);

    lang_reset_list_cache();
    rm_rf(dir);
}

static void test_read_as_json_parse_does(void)
{
    char dir[] = "/tmp/homeplus-lang-read-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");

    write_f(dir, "sv.json", "{\"strings\":{\"On\":\"P\\u00e5\"}}");
    char p[512];
    snprintf(p, sizeof p, "%s/sv.json", dir);
    LangInfo info;
    CHECK(lang_read_meta(p, &info) == 0, "sv read");
    SAME(info.name, "sv", "a file that doesn't say is under its tag");
    SAME(info.status, "draft", "and a draft");

    /* a key written twice: the last one, as JSON.parse keeps it */
    write_f(dir, "de.json", "{\"strings\":{\"On\":\"Ein\",\"Off\":\"Aus\",\"On\":\"An\",\"Off\":\"\"}}");
    CHECK(lang_use("de", dir) == 1, "use de");
    SAME(tr("On"), "An", "the last of two");
    SAME(tr("Off"), "Off", "the last one is empty: English");
    const char *none[] = { "Home Button" };
    cJSON *w = lang_words_json(none, 1);
    CHECK(w && cJSON_GetArraySize(w) == 0, "a language with none of the texts still gives words, empty");
    cJSON_Delete(w);

    /* what JSON.parse refuses */
    write_f(dir, "fr.json", "\xEF\xBB\xBF{\"strings\":{\"On\":\"Oui\"}}");
    write_f(dir, "es.json", "{\"strings\":{\"On\":\"Si\"}} and more");
    CHECK(lang_use("fr", dir) == 0, "a byte order mark");
    CHECK(lang_use("es", dir) == 0, "text after the value");
    write_f(dir, "it.json", "{\"strings\":{\"On\":\"Si\"}}\n \t");
    CHECK(lang_use("it", dir) == 1, "space after the value is fine");
    CHECK(lang_use("inner/pl", dir) == 0, "a path is no tag");

    /* a name too long to keep: the tag, not a part of the name */
    char longname[400], file[500];
    memset(longname, 'x', 300);
    longname[300] = '\0';
    snprintf(file, sizeof file, "{\"name\":\"%s\",\"strings\":{}}", longname);
    write_f(dir, "nl.json", file);
    snprintf(p, sizeof p, "%s/nl.json", dir);
    CHECK(lang_read_meta(p, &info) == 0, "nl read");
    SAME(info.name, "nl", "a name of 300 bytes");

    lang_clear();
    rm_rf(dir);
}

static void listed_as(const char *dir, char *out, size_t cap)
{
    LangInfo *list = NULL;
    int n = 0;
    CHECK(lang_list(dir, &list, &n) == 0, "list");
    out[0] = '\0';
    for (int i = 0; i < n; i++) {
        snprintf(out + strlen(out), cap - strlen(out), "%s%s %s %s", i ? "; " : "", list[i].tag, list[i].name, list[i].status);
    }
    free(list);
}

static void test_list_follows_the_files(void)
{
    char dir[] = "/tmp/homeplus-lang-change-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    lang_reset_list_cache();
    write_f(dir, "de.json", "{\"name\":\"Deutsch\",\"status\":\"draft\",\"strings\":{}}");
    write_f(dir, "cs.json", "{\"name\":\"\\u010ce\\u0161tina\",\"strings\":{}}");
    write_f(dir, "fr.json", "{\"name\":\"Fran\\u00e7ais\",\"strings\":[");
    char got[512];
    listed_as(dir, got, sizeof got);
    SAME(got, "cs \xC4\x8C" "e\xC5\xA1tina draft; de Deutsch draft; en English checked", "as they are");

    write_f(dir, "de.json", "{\"name\":\"Deutsch (neu)\",\"status\":\"checked\",\"strings\":{}}");
    char p[512];
    snprintf(p, sizeof p, "%s/cs.json", dir);
    unlink(p);
    write_f(dir, "fr.json", "{\"name\":\"Fran\\u00e7ais\",\"strings\":{}}");
    listed_as(dir, got, sizeof got);
    SAME(got, "de Deutsch (neu) checked; en English checked; fr Fran\xC3\xA7" "ais draft", "read again once changed");
    listed_as("/nonexistent/homeplus", got, sizeof got);
    SAME(got, "en English checked", "no folder: English alone");
    lang_reset_list_cache();
    rm_rf(dir);
}

/* the shipped languages, in the order they're listed: by their own names */
static void test_shipped_order(void)
{
    const char *dirs[] = { "../native/assets/locales", "native/assets/locales" };
    const char *dir = access(dirs[0], R_OK) == 0 ? dirs[0] : dirs[1];
    lang_reset_list_cache();
    LangInfo *list = NULL;
    int n = 0;
    CHECK(lang_list(dir, &list, &n) == 0, "list shipped");
    char got[256] = "";
    for (int i = 0; i < n; i++) snprintf(got + strlen(got), sizeof got - strlen(got), "%s%s", i ? " " : "", list[i].tag);
    SAME(got, "ca cs de en es fr it hu nl pl pt-BR sv vi ru zh-Hans zh-Hant", "shipped order");

    /* choosing one reads no other language's file, and comes to the same */
    const char *const tvs[] = { "", "en-US", "it-IT", "de", "pt-PT", "pt_BR", "zh-Hant-TW", "zh-HK", "zh-CN", "zh", "ru-RU", "nb-NO", "-de", "d", NULL };
    const char *const picks[] = { "auto", "en", "it", "zh-Hans", "pt-PT", "xx", "", NULL };
    for (size_t t = 0; t < sizeof tvs / sizeof *tvs; t++) {
        for (size_t k = 0; k < sizeof picks / sizeof *picks; k++) {
            LangInfo *few = NULL;
            int nfew = 0;
            CHECK(lang_list_for(dir, picks[k], tvs[t], &few, &nfew) == 0 && nfew <= 4, "%d for \"%s\" on \"%s\"", nfew,
                  picks[k] ? picks[k] : "-", tvs[t] ? tvs[t] : "-");
            SAME(lang_choose(picks[k], tvs[t], few, nfew), lang_choose(picks[k], tvs[t], list, n), tvs[t] ? tvs[t] : "-");
            const LangInfo *a = lang_offer(picks[k], tvs[t], few, nfew, 0), *b = lang_offer(picks[k], tvs[t], list, n, 0);
            SAME(a ? a->tag : "none", b ? b->tag : "none", "the offer too");
            free(few);
        }
    }
    free(list);
    lang_reset_list_cache();
}

static void test_tv_languages_and_offers(void)
{
    const LangInfo has[] = {
        { "de", "Deutsch", "checked", "de-DE" },
        { "it", "Italiano", "draft", "it-IT" },
        { "pt-BR", "Portugu\xC3\xAAs (Brasil)", "checked", "pt-BR" },
        { "pt-PT", "Portugu\xC3\xAAs (Portugal)", "checked", "pt-PT" },
    };
    SAME(lang_choose("auto", "pt-PT", has, 4), "pt-PT", "the region's of two");
    SAME(lang_choose("auto", "pt-AO", has, 4), "pt-BR", "else the first");
    const char *odd[] = { "", "-", "dex", "d" };
    for (size_t i = 0; i < sizeof odd / sizeof odd[0]; i++) SAME(lang_choose("auto", odd[i], has, 4), "en", odd[i]);
    SAME(lang_choose("auto", NULL, has, 4), "en", "no TV language");
    SAME(lang_choose(NULL, "de-DE", has, 4), "de", "nothing picked is Automatic");
    SAME(lang_choose("auto", "de-DE", has, 0), "en", "no languages");
    const char *picked[] = { "", "../de", "DE" };
    for (size_t i = 0; i < sizeof picked / sizeof picked[0]; i++) SAME(lang_choose(picked[i], "de-DE", has, 4), "de", "no choice");
    SAME(lang_choose("fr", "it-IT", has, 4), "en", "a pick whose file is gone, and a draft");
    const LangInfo *f = lang_for_tv("it-CH", has, 4);
    CHECK(f && !strcmp(f->tag, "it"), "a draft too, for offering it");
    CHECK(lang_for_tv("nb-NO", has, 4) == NULL, "not one Home+ has");
    f = lang_offer(NULL, "it-IT", has, 4, 0);
    CHECK(f && !strcmp(f->tag, "it"), "nothing picked is Automatic: offered");
    CHECK(lang_offer("it", "it-IT", has, 4, 0) == NULL, "picked already");
    CHECK(lang_offer("auto", "nb-NO", has, 4, 0) == NULL, "nothing to offer");
}

static void test_texts_a_source_asks_for(void)
{
    const char *src =
        "// as in tr('A comment\\'s example')\n"
        "const a = tr('Kept'); // tr(\"After the code\")\n"
        "/* tr(\"In a block\")\n"
        " * tn('...') */ const b = tr(\"After a block\");\n"
        "const c = get('http://tv/') + tr('After a link');\n"
        "const d = `${base}//x` + tr('After a template');\n"
        "const e = s.replace(/https?:\\/\\//, '') + tr('After an expression');\n"
        "const f = s.replace(/['\"/]/g, '').split(/\\s*\\/\\/\\s*/) + tr('After quotes in one');\n"
        "const g = total / 2 / parts + tr('After a division'); // it's tr('Not this')\n"
        "const h = it's + tr('After a stray apostrophe');\n";
    const char *funcs[] = { "tr", "tn" };
    char **texts = NULL;
    int n = 0;
    CHECK(lang_texts_in(src, funcs, 2, &texts, &n) == 0, "texts_in");
    char got[1024] = "";
    for (int i = 0; i < n; i++) snprintf(got + strlen(got), sizeof got - strlen(got), "%s%s", i ? "|" : "", texts[i]);
    SAME(got, "Kept|After a block|After a link|After a template|After an expression|After quotes in one|After a division|"
              "After a stray apostrophe", "comments");
    lang_free_texts(texts, n);

    CHECK(lang_texts_in("tr(\"Open\") /* tr(\"never closed\")", funcs, 1, &texts, &n) == 0 && n == 1, "unclosed comment");
    if (n == 1) SAME(texts[0], "Open", "the one before it");
    lang_free_texts(texts, n);
    CHECK(lang_texts_in("tr(\"\\ud83d\\ude00 ok\")", funcs, 1, &texts, &n) == 0 && n == 1, "surrogates");
    if (n == 1) SAME(texts[0], "\xF0\x9F\x98\x80 ok", "one character");
    lang_free_texts(texts, n);

    char dir[] = "/tmp/homeplus-lang-qml-XXXXXX";
    CHECK(mkdtemp(dir) != NULL, "mkdtemp");
    write_f(dir, "Panel.qml", "Item {\n  function tr(s) { return s }\n  Text { text: view.tr(\"Settings\") }\n"
                              "  Text { text: tr(edit ? \"Done\" : \"Edit\") }\n}\n");
    write_f(dir, "Other.qml", "Text { text: view.tr(\"Settings\") + view.tr(\"Close All\") }\n");
    write_f(dir, "notes.txt", "tr(\"Not QML\")");
    CHECK(lang_qml_texts(dir, &texts, &n) == 0, "qml texts");
    got[0] = '\0';
    for (int i = 0; i < n; i++) snprintf(got + strlen(got), sizeof got - strlen(got), "%s%s", i ? "|" : "", texts[i]);
    SAME(got, "Settings|Close All|Done|Edit", "by file name, each once");
    lang_free_texts(texts, n);
    rm_rf(dir);
}

int main(void)
{
    test_placeholders_fixture();
    test_use_tr_problem();
    test_choose_and_offer();
    test_list_and_texts();
    test_read_as_json_parse_does();
    test_list_follows_the_files();
    test_shipped_order();
    test_tv_languages_and_offers();
    test_texts_a_source_asks_for();
    if (failures) {
        printf("lang_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("lang_test: ok\n");
    return 0;
}

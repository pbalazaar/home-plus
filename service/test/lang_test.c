/* Unit tests for service/src/lang.c (100% parity with test/lang.test.js + placeholders.json) */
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

#define SAME(got, want, msg) \
    CHECK((got) != NULL && strcmp((got), (want)) == 0, "%s: got '%s', want '%s'", (msg), (got) ? (got) : "(null)", (want))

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

    const char *bad_tags[] = { "fr", "it", "es", "ca", "nl", "hu", "../de", "de.json", "d", "a-very-long-tag-nobody", "de-" };
    for (size_t i = 0; i < sizeof bad_tags / sizeof bad_tags[0]; i++) {
        lang_use("de", dir);
        CHECK(lang_use(bad_tags[i], dir) == 0, "refused tag %s", bad_tags[i]);
        SAME(lang_tag(), "en", "reset to en after bad tag");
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
    }
    free(list);

    /* JS/QML textsIn parity with test/lang.test.js */
    const char *src =
        "const a = tr('Home Button');\n"
        "row(tr(\"Clock\"), tr(on ? 'On' : \"Off\"), tr(e.title));\n"
        "const b = { title: tn('Picture Mode'), text: view.tr(\"Can\\'t do that\\nyet \\u00b7 sorry\") };\n"
        "const c = tr('One text ' +\n  \"over two lines\");\n"
        "const d = str('not a text') + tr(names['key']);\n"
        "// tr('Commented')\n"
        "/* tr(\"Block\") */ const e = s.replace(/https?:\\/\\//, '') + tr('After regex');\n";
    const char *funcs[] = { "tr", "tn" };
    char **texts = NULL;
    int ntexts = 0;
    CHECK(lang_texts_in(src, funcs, 2, &texts, &ntexts) == 0, "texts_in");
    const char *want[] = {
        "Home Button", "Clock", "On", "Off", "Picture Mode",
        "Can't do that\nyet \xC2\xB7 sorry", "One text over two lines", "After regex"
    };
    CHECK(ntexts == 8, "ntexts=%d (want 8)", ntexts);
    for (int i = 0; i < ntexts && i < 8; i++) SAME(texts[i], want[i], "textsIn item");
    lang_free_texts(texts, ntexts);

    /* QML texts on real native/qml */
    const char *qmldirs[] = { "../native/qml", "native/qml" };
    int qrc = -1;
    for (int i = 0; i < 2 && qrc < 0; i++) qrc = lang_qml_texts(qmldirs[i], &texts, &ntexts);
    CHECK(qrc == 0 && ntexts > 20, "real native/qml texts count=%d", ntexts);
    lang_free_texts(texts, ntexts);

    lang_reset_list_cache();
    rm_rf(dir);
}

int main(void)
{
    test_placeholders_fixture();
    test_use_tr_problem();
    test_choose_and_offer();
    test_list_and_texts();
    if (failures) {
        printf("lang_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("lang_test: ok\n");
    return 0;
}

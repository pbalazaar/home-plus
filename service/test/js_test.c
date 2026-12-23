/* js.c: what JavaScript makes of a value, and of a text's length. */
#include "js.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures;

#define CHECK(cond, ...)                               \
    do {                                               \
        if (!(cond)) {                                 \
            failures++;                                \
            printf("  FAIL (line %d): ", __LINE__);    \
            printf(__VA_ARGS__);                       \
            printf("\n");                              \
        }                                              \
    } while (0)

static void test_yes(void)
{
    static const struct { const char *json; int yes; } cases[] = {
        { "null", 0 }, { "false", 0 }, { "0", 0 }, { "-0", 0 }, { "\"\"", 0 },
        { "true", 1 }, { "1", 1 }, { "0.5", 1 }, { "\"0\"", 1 }, { "\"false\"", 1 }, { "[]", 1 }, { "{}", 1 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        cJSON *v = cJSON_Parse(cases[i].json);
        CHECK(js_yes(v) == cases[i].yes, "%s", cases[i].json);
        cJSON_Delete(v);
    }
    CHECK(!js_yes(NULL), "a missing one");
}

static void test_get(void)
{
    cJSON *o = cJSON_Parse("{\"a\":\"x\",\"n\":5,\"A\":\"y\"}"), *list = cJSON_Parse("[1]");
    CHECK(!strcmp(js_str(o, "a"), "x") && !strcmp(js_str(o, "A"), "y"), "by its exact name");
    CHECK(!strcmp(js_str(o, "n"), "") && !strcmp(js_str(o, "none"), ""), "no string: nothing");
    CHECK(!js_get(list, "a") && !js_get(NULL, "a"), "no object: nothing");
    cJSON_Delete(o);
    cJSON_Delete(list);
}

static void test_whole(void)
{
    static const struct { double n; int64_t far; int near; } cases[] = {
        { 0, 0, 0 }, { 12.9, 12, 12 }, { -12.9, -12, -12 }, { NAN, 0, 0 }, { 3e9, 3000000000, INT32_MAX }, { -3e9, -3000000000, INT32_MIN },
        { 1e300, 9007199254740992, INT32_MAX }, { -INFINITY, -9007199254740992, INT32_MIN }, { INFINITY, 9007199254740992, INT32_MAX },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        CHECK(js_to_int64(cases[i].n) == cases[i].far && js_to_int(cases[i].n) == cases[i].near, "%g: %lld, %d", cases[i].n,
              (long long)js_to_int64(cases[i].n), js_to_int(cases[i].n));
    }
}

static void test_set(void)
{
    cJSON *o = cJSON_Parse("{\"a\":1,\"b\":2}");
    js_set(o, "a", cJSON_CreateString("x"));
    js_set(o, "c", cJSON_CreateTrue());
    js_set(o, "d", NULL);
    char *text = cJSON_PrintUnformatted(o);
    CHECK(!strcmp(text, "{\"a\":\"x\",\"b\":2,\"c\":true}"), "%s", text);
    free(text);
    cJSON_Delete(o);
}

static void test_parse(void)
{
    static const struct { const char *text; int json; } cases[] = {
        { "{\"a\":1}", 1 }, { " [1] \r\n", 1 }, { "null", 1 }, { "{\"a\":1} x", 0 }, { "{\"a\":1}{}", 0 }, { "{\"a\":", 0 }, { "", 0 }, { "  ", 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        cJSON *v = js_parse(cases[i].text, strlen(cases[i].text));
        CHECK((v != NULL) == cases[i].json, "'%s'", cases[i].text);
        cJSON_Delete(v);
    }
    CHECK(!js_parse(NULL, 0), "nothing");
}

/* Half a character, which JavaScript can write (a text cut in the middle of an emoji): U+FFFD, not the end of everything */
static void test_half_characters(void)
{
#define HALF "\xEF\xBF\xBD"
#define EMOJI "\xF0\x9F\x98\x80"
    static const struct { const char *json, *text; } cases[] = {
        { "\"\\ud83d\\ude00\"", EMOJI }, { "\"\\ud83d\"", HALF }, { "\"\\ude00\"", HALF }, { "\"a\\ud83d b\"", "a" HALF " b" },
        { "\"\\ud83d\\ud83d\\ude00\"", HALF EMOJI }, { "\"\\ud83d\\u0041\"", HALF "A" }, { "\"\\ud83dabcdef\"", HALF "abcdef" },
        { "\"\\ud83d\\n\\n\\n\"", HALF "\n\n\n" }, { "\"\\ude00\\ud83d\"", HALF HALF }, { "\"\\ud800\\udfff\"", "\xF0\x90\x8F\xBF" },
        { "\"\\udbff\\udfff\\ud7ff\\ue000\"", "\xF4\x8F\xBF\xBF\xED\x9F\xBF\xEE\x80\x80" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        cJSON *v = js_parse(cases[i].json, strlen(cases[i].json));
        CHECK(cJSON_IsString(v) && !strcmp(v->valuestring, cases[i].text), "%s: %s", cases[i].json, cJSON_IsString(v) ? v->valuestring : "refused");
        cJSON_Delete(v);
    }
    cJSON *o = js_parse("{\"\\ud83d\":[\"\\ud83d\"],\"b\":1}", 27);
    CHECK(o && js_get(o, HALF) && js_get(o, "b"), "in a name, with the rest there");
    cJSON_Delete(o);
}

static void test_number(void)
{
    static const struct { const char *json; double n; } cases[] = {
        { "5", 5 }, { "-0.5", -0.5 }, { "null", 0 }, { "false", 0 }, { "true", 1 }, { "\"\"", 0 }, { "\"  \"", 0 },
        { "\"12\"", 12 }, { "\" 1.5e2\\n\"", 150 }, { "\"\xC2\xA0" "7\xE3\x80\x80\"", 7 },
        { "\"12px\"", NAN }, { "\"1 2\"", NAN }, { "\"nan\"", NAN }, { "\"infinity\"", NAN }, { "\"-\"", NAN },
        { "{}", NAN }, { "[1]", NAN }, /* (JavaScript makes 1 of that) */
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        cJSON *v = cJSON_Parse(cases[i].json);
        double n = js_number(v), z = js_number_or_0(v);
        CHECK(isnan(cases[i].n) ? isnan(n) : n == cases[i].n, "%s: %g", cases[i].json, n);
        CHECK(z == (isnan(cases[i].n) ? 0 : cases[i].n), "%s or 0: %g", cases[i].json, z);
        cJSON_Delete(v);
    }
    CHECK(isnan(js_number(NULL)) && js_number_or_0(NULL) == 0, "a missing one");
    cJSON *o = cJSON_Parse("{\"n\":12.9,\"s\":\"3\",\"w\":\"three\"}");
    CHECK(js_int(o, "n") == 12 && js_int(o, "s") == 3, "a whole number, and one written as a text");
    CHECK(js_int(o, "w") == 0 && js_int(o, "none") == 0 && js_int(NULL, "n") == 0, "none");
    cJSON_Delete(o);
}

static void test_trim(void)
{
    static const struct { const char *s, *want; } cases[] = {
        { "", "" }, { "abc", "abc" }, { "  a b\t\r\n", "a b" }, { " \n ", "" },
        { "\xC2\xA0\xEF\xBB\xBF" "a\xE2\x80\xAF\xE1\x9A\x80", "a" }, { "\xE3\x80\x80\xE6\x97\xA5\xE2\x81\x9F", "\xE6\x97\xA5" },
        { "\xE2\x80\x8B" "a", "\xE2\x80\x8B" "a" }, /* (a space of no width is no white space) */
        { "a\xC2", "a\xC2" }, { "\xE2\x80", "\xE2\x80" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        char *got = js_trimmed(cases[i].s);
        CHECK(got && !strcmp(got, cases[i].want), "case %zu: '%s'", i, got ? got : "?");
        free(got);
    }
    char *none = js_trimmed(NULL);
    CHECK(none && !none[0], "nothing");
    free(none);
    CHECK(js_trim_end("ab  ", 4) == 2 && js_trim_end("ab  ", 2) == 2 && js_trim_end("  ", 2) == 0, "its end alone");
}

static void first_is(const char *s, size_t units, const char *want)
{
    char *got = js_first(s, units);
    CHECK(got && !strcmp(got, want), "the first %zu of '%s': '%s', not '%s'", units, s, got ? got : "?", want);
    free(got);
}

static void test_length(void)
{
    CHECK(js_length("") == 0 && js_length(NULL) == 0, "nothing");
    CHECK(js_length("perch\xC3\xA9") == 6, "a letter with an accent is one");
    CHECK(js_length("\xF0\x9F\x98\x80") == 2, "an emoji is two");
    first_is("abc", 5, "abc");
    first_is("abc", 2, "ab");
    first_is("perch\xC3\xA9 no", 6, "perch\xC3\xA9");
    first_is("a\xF0\x9F\x98\x80" "b", 2, "a"); /* (JavaScript would leave half of it) */
    first_is("a\xF0\x9F\x98\x80" "b", 3, "a\xF0\x9F\x98\x80");
    first_is("x\xE2\x82", 9, "x\xE2\x82"); /* (cut short already: read no further than its end) */
}

int main(void)
{
    test_yes();
    test_get();
    test_whole();
    test_set();
    test_parse();
    test_half_characters();
    test_number();
    test_trim();
    test_length();
    printf(failures ? "js_test: %d failed\n" : "js_test: ok\n", failures);
    return failures ? 1 : 0;
}

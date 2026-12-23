/* titles.c: a title without its year, season or part, and what two spellings of one have in common. */
#include "titles.h"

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

static void test_clean(void)
{
    static const struct { const char *title, *want; int year; } cases[] = {
        { "Dune", "Dune", 0 }, { " Dune (2021) ", "Dune", 2021 }, { "Dune(2021)", "Dune(2021)", 0 },
        { "Dune (1821)", "Dune (1821)", 0 }, { "Dune (20211)", "Dune (20211)", 0 }, { "1923", "1923", 0 }, { "(1999)", "(1999)", 0 },
        { "Dark (Staffel 2)", "Dark", 0 }, { "Dark (staffel 2) (2019)", "Dark", 2019 }, { "Dark: Season 3", "Dark", 0 },
        { "Elite - \xC3\xA9VAD 12", "Elite", 0 }, { "Bron | S\xC3\x84SONG 1", "Bron", 0 }, { "Dark Season 3", "Dark Season 3", 0 },
        { "Dark: Season", "Dark: Season", 0 }, { "Dark: Season3", "Dark: Season3", 0 }, { "It - Part 2", "It", 0 },
        { "It: Teil  2", "It", 0 }, { "The Queen's Gambit: Limited Series", "The Queen's Gambit", 0 },
        { "Chernobyl - miniserie", "Chernobyl", 0 }, { "Chernobyl: Miniseries", "Chernobyl", 0 }, { "Miniseries", "Miniseries", 0 },
        { "Dark: Season 1 - Part 2", "Dark: Season 1", 0 }, { "\xE3\x80\x80" "Dark\xC2\xA0(Saison\xC2\xA0" "2)", "Dark", 0 },
        { "", "", 0 }, { NULL, "", 0 },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        int year = -1;
        char *got = title_clean(cases[i].title, &year);
        CHECK(got && !strcmp(got, cases[i].want) && year == cases[i].year, "'%s': '%s' %d", cases[i].title ? cases[i].title : "-", got ? got : "?", year);
        free(got);
    }
}

static void test_letters(void)
{
    static const struct { const char *title, *want; } cases[] = {
        { "Disney+", "disneyplus" }, { "Disney Plus", "disneyplus" }, { "Rai Play", "raiplay" }, { "24", "24" },
        { "Pok\xC3\xA9mon!", "pokmon" }, { "\xC4\xB0" "ce", "ice" }, { "\xE2\x84\xAA", "k" }, { "\xE6\x97\xA5\xE6\x9C\xAC", "" }, { "", "" }, { NULL, "" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        char *got = title_letters(cases[i].title);
        CHECK(got && !strcmp(got, cases[i].want), "'%s': '%s'", cases[i].title ? cases[i].title : "-", got ? got : "?");
        free(got);
    }
}

int main(void)
{
    test_clean();
    test_letters();
    CHECK(is_imdb_id("tt0903747") && is_imdb_id("tt1"), "an id");
    CHECK(!is_imdb_id("tt") && !is_imdb_id("tt12x") && !is_imdb_id("t12") && !is_imdb_id("tt12:1:2") && !is_imdb_id("") && !is_imdb_id(NULL), "none");
    printf(failures ? "titles_test: %d failed\n" : "titles_test: ok\n", failures);
    return failures ? 1 : 0;
}

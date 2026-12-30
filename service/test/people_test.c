/* people.c: the household in config.json: whose sign-ins are at the top, whose are put away. */
#include "people.h"

#include "js.h"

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

static int same(const cJSON *cfg, const char *want)
{
    cJSON *w = cJSON_Parse(want);
    int ok = w && cJSON_Compare(cfg, w, 1);
    if (!ok) {
        char *is = cJSON_PrintUnformatted(cfg);
        printf("  it is %s\n", is);
        free(is);
    }
    cJSON_Delete(w);
    return ok;
}

static int refuses(int rc, LangProblem **err, const char *why)
{
    char *said = *err ? lang_shown(*err) : NULL;
    int ok = rc == -1 && said && strstr(said, why);
    free(said);
    problem_free(*err);
    *err = NULL;
    return ok;
}

static void test_names(void)
{
    static const char *const cases[][2] = {
        { "  Anna ", "Anna" }, { "An\nna", "An na" }, { "", "" }, { " \t ", "" }, { NULL, "" },
        { "abcdefghijklmnopqrstuvwxyz", "abcdefghijklmnopqrstuvwx" }, { "abcdefghijklmnopqrstuvw xyz", "abcdefghijklmnopqrstuvw" },
        { "\xC3\x89mile", "\xC3\x89mile" },
    };
    for (size_t i = 0; i < sizeof cases / sizeof *cases; i++) {
        char *is = people_name(cases[i][0]);
        CHECK(!strcmp(is, cases[i][1]), "'%s': '%s'", cases[i][0] ? cases[i][0] : "-", is);
        free(is);
    }
}

/* Home+ as each has made it goes with them; what's the TV's stays */
static void test_settings(void)
{
    static const char TV[] = "\"homeMode\":\"watch\",\"tmdbKey\":\"k\",\"onboarded\":true,";
    char want[1200];
    LangProblem *err = NULL;
    snprintf(want, sizeof want, "{%s\"prefs\":{\"iconLook\":\"clear\",\"largeText\":2,\"chooseProfile\":false},\"layout\":{\"order\":[\"a\"]},"
             "\"controlCenter\":[1],\"language\":\"it\",\"immich\":{\"key\":\"i\"},\"plex\":1}", TV);
    cJSON *cfg = cJSON_Parse(want);
    CHECK(!people_add(cfg, "Anna", "Bea", &err) && !people_use(cfg, "2", &err), "someone new");
    CHECK(js_get(js_get(cfg, "prefs"), "largeText") && js_get(cfg, "layout") && js_get(cfg, "controlCenter") && js_get(cfg, "immich")
          && !strcmp(js_str(cfg, "language"), "it") && !js_get(cfg, "plex"), "starts with Home+ as it was, not with Anna's Plex");
    js_set(cfg, "prefs", cJSON_Parse("{\"iconLook\":\"dark\",\"chooseProfile\":true}"));
    js_set(cfg, "language", cJSON_CreateString("fr"));
    cJSON_DeleteItemFromObject(cfg, "layout");
    cJSON_DeleteItemFromObject(cfg, "immich");
    CHECK(!people_use(cfg, "1", &err), "back to Anna");
    cJSON *people = cJSON_DetachItemFromObject(cfg, "people");
    snprintf(want, sizeof want, "{%s\"prefs\":{\"iconLook\":\"clear\",\"largeText\":2,\"chooseProfile\":true},\"layout\":{\"order\":[\"a\"]},"
             "\"controlCenter\":[1],\"language\":\"it\",\"immich\":{\"key\":\"i\"},\"plex\":1}", TV);
    CHECK(same(cfg, want), "all of it as she left it, but whether the TV asks who's watching");
    cJSON_AddItemToObject(cfg, "people", people);
    CHECK(!people_use(cfg, "2", &err) && !js_get(cfg, "layout") && !js_get(cfg, "immich") && !js_get(js_get(cfg, "prefs"), "largeText")
          && !strcmp(js_str(js_get(cfg, "prefs"), "iconLook"), "dark") && !strcmp(js_str(cfg, "language"), "fr"), "and Bea's as she did");
    cJSON_DeleteItemFromObject(cfg, "prefs");
    CHECK(!people_use(cfg, "1", &err) && !js_get(js_get(cfg, "prefs"), "chooseProfile"), "nothing said about asking: it does");
    js_set((cJSON *)js_get(cfg, "prefs"), "chooseProfile", cJSON_CreateFalse());
    CHECK(!people_use(cfg, "2", &err) && cJSON_IsFalse(js_get(js_get(cfg, "prefs"), "chooseProfile")), "said, with no preferences of hers");
    cJSON_Delete(cfg);
}

static void test_changes(void)
{
    LangProblem *err = NULL;
    cJSON *cfg = cJSON_Parse("{\"stremioAuthKey\":\"s\",\"stremioEmail\":\"e\",\"plex\":{\"token\":\"p\"},\"traktClientId\":\"c\",\"traktAccess\":\"t\"}");
    char *was = cJSON_PrintUnformatted(cfg);
    CHECK(!people_count(cfg) && !strcmp(people_now(cfg), "1") && !people_other(cfg), "one person, with no name");
    CHECK(refuses(people_add(cfg, "", "Bea", &err), &err, "Type a name") && refuses(people_add(cfg, "Anna", " ", &err), &err, "Type a name")
          && refuses(people_add(cfg, "Anna", " Anna", &err), &err, "already"), "both names are wanted, and two");
    CHECK(same(cfg, was), "refused, it's as it was");
    free(was);

    CHECK(!people_add(cfg, "Anna", "Bea", &err), "a second one");
    CHECK(same(cfg, "{\"stremioAuthKey\":\"s\",\"stremioEmail\":\"e\",\"plex\":{\"token\":\"p\"},\"traktClientId\":\"c\",\"traktAccess\":\"t\","
               "\"people\":{\"now\":\"1\",\"last\":2,\"list\":[{\"id\":\"1\",\"name\":\"Anna\",\"color\":0},"
               "{\"id\":\"2\",\"name\":\"Bea\",\"color\":1,\"own\":{\"stremioAuthKey\":\"s\",\"stremioEmail\":\"e\"}}]}}"), "with Stremio, and nothing else of the first's");
    CHECK(!strcmp(people_last(cfg), "2") && !strcmp(people_other(cfg), "2"), "the last, the other");
    CHECK(!people_use(cfg, "2", &err), "in use");
    CHECK(same(cfg, "{\"stremioAuthKey\":\"s\",\"stremioEmail\":\"e\",\"traktClientId\":\"c\","
               "\"people\":{\"now\":\"2\",\"last\":2,\"list\":[{\"id\":\"1\",\"name\":\"Anna\",\"color\":0,\"own\":{\"stremioAuthKey\":\"s\","
               "\"stremioEmail\":\"e\",\"plex\":{\"token\":\"p\"},\"traktAccess\":\"t\"}},{\"id\":\"2\",\"name\":\"Bea\",\"color\":1}]}}"),
          "their sign-ins at the top, the first's put away, everyone's where they were");
    CHECK(people_holder(cfg, "stremioAuthKey", "s") == cfg, "the one in use comes first");
    cJSON *own = people_holder(cfg, "traktAccess", "t");
    CHECK(own && own != cfg && js_get(own, "plex"), "a sign-in put away is found");
    CHECK(!people_holder(cfg, "traktAccess", "x") && !people_holder(cfg, "traktAccess", ""), "nobody's isn't");

    CHECK(refuses(people_use(cfg, "7", &err), &err, "no such") && refuses(people_remove(cfg, "2", &err), &err, "no such")
          && refuses(people_color(cfg, "1", PEOPLE_COLORS, &err), &err, "no such"), "who isn't there, who's in use, a colour there isn't");
    CHECK(refuses(people_rename(cfg, "1", "Bea", &err), &err, "already") && !people_rename(cfg, "1", "Anna", &err) && !people_rename(cfg, "1", "Annie", &err), "a name");
    CHECK(!people_color(cfg, "1", 4, &err), "a colour");
    cJSON *shown = people_json(cfg);
    CHECK(same(shown, "{\"now\":\"2\",\"list\":[{\"id\":\"1\",\"name\":\"Annie\",\"color\":4},{\"id\":\"2\",\"name\":\"Bea\",\"color\":1}]}"), "nobody's sign-ins are said");
    cJSON_Delete(shown);
    CHECK(!people_use(cfg, "1", &err) && !strcmp(js_str(js_get(cfg, "plex"), "token"), "p") && !strcmp(js_str(cfg, "traktAccess"), "t"), "and back");
    CHECK(!people_remove(cfg, "2", &err) && people_count(cfg) == 1, "gone");
    CHECK(!people_add(cfg, "", "Bea", &err) && !strcmp(people_last(cfg), "3"), "another has another id, and the first a name already");
    for (int i = people_count(cfg); i < PEOPLE_MOST; i++) {
        char name[16];
        snprintf(name, sizeof name, "P%d", i);
        CHECK(!people_add(cfg, "", name, &err), "%s", name);
    }
    CHECK(refuses(people_add(cfg, "", "One more", &err), &err, "room"), "no more than there's room for");
    unsigned seen = 0;
    shown = people_json(cfg);
    cJSON *p;
    cJSON_ArrayForEach(p, js_get(shown, "list")) seen |= 1u << js_to_int(js_get(p, "color")->valuedouble);
    CHECK(seen == (1u << PEOPLE_COLORS) - 1, "each has a colour of their own");
    cJSON_Delete(shown);
    cJSON_Delete(cfg);
}

int main(void)
{
    test_names();
    test_changes();
    test_settings();
    cJSON *odd = cJSON_Parse("{\"people\":{\"now\":\"9\",\"list\":[{\"id\":\"1\",\"own\":3},7,{\"id\":\"2\",\"own\":{\"plex\":1}}]},\"plex\":2}");
    CHECK(!people_use(odd, "2", NULL) && js_get(odd, "plex")->valueint == 1 && people_use(odd, "x", NULL) == -1, "a file someone changed");
    cJSON_Delete(odd);
    printf(failures ? "people_test: %d failed\n" : "people_test: ok\n", failures);
    return failures != 0;
}

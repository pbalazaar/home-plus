/* Home+'s service: the people of the household. See people.h. */
#include "people.h"

#include "js.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define NAME_LETTERS 24

/* A person's own: their sign-ins, and Home+ as they've made it (the wallpaper's file is wallpaper.c's). start: someone new
 * starts with what the one in use has. All else is the TV's: the Home button and the remote's keys, updates, TMDB's key, the
 * apps' and servers' addresses. */
static const struct { const char *key; int start; } OWN[] = {
    { "stremioAuthKey", 1 }, { "stremioEmail", 1 }, { "traktAccess", 0 }, { "traktRefresh", 0 }, { "traktExpires", 0 },
    { "youtubeAccess", 0 }, { "youtubeRefresh", 0 }, { "youtubeExpires", 0 }, { "jellyfin", 0 }, { "plex", 0 }, { "emby", 0 },
    { "prefs", 1 }, { "layout", 1 }, { "controlCenter", 1 }, { "language", 1 }, { "immich", 1 },
};
#define OWN_COUNT (sizeof OWN / sizeof *OWN)

static cJSON *list_of(const cJSON *cfg)
{
    cJSON *list = (cJSON *)js_get(js_get(cfg, "people"), "list");
    return cJSON_IsArray(list) ? list : NULL;
}

static cJSON *find(const cJSON *cfg, const char *id)
{
    cJSON *p;
    cJSON_ArrayForEach(p, list_of(cfg)) if (id && *id && !strcmp(js_str(p, "id"), id)) return p;
    return NULL;
}

int people_count(const cJSON *cfg) { return cJSON_GetArraySize(list_of(cfg)); }

const char *people_now(const cJSON *cfg)
{
    const char *now = js_str(js_get(cfg, "people"), "now");
    return *now ? now : PEOPLE_FIRST;
}

static int color_of(const cJSON *p)
{
    int c = js_to_int(js_number_or_0(js_get(p, "color")));
    return c < 0 || c >= PEOPLE_COLORS ? 0 : c;
}

cJSON *people_json(const cJSON *cfg)
{
    cJSON *o = cJSON_CreateObject(), *list, *p;
    cJSON_AddStringToObject(o, "now", people_now(cfg));
    list = cJSON_AddArrayToObject(o, "list");
    cJSON_ArrayForEach(p, list_of(cfg)) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", js_str(p, "id"));
        cJSON_AddStringToObject(it, "name", js_str(p, "name"));
        cJSON_AddNumberToObject(it, "color", color_of(p));
        if (*js_str(p, "picture")) cJSON_AddStringToObject(it, "picture", js_str(p, "picture"));
        cJSON_AddItemToArray(list, it);
    }
    return o;
}

char *people_name(const char *typed)
{
    char *s = js_trimmed(typed);
    for (char *c = s; c && *c; c++) if ((unsigned char)*c < 0x20 || *c == 0x7f) *c = ' ';
    char *name = js_first(s ? s : "", NAME_LETTERS);
    free(s);
    if (name) js_trim(name);
    return name ? name : strdup("");
}

const char *people_last(const cJSON *cfg)
{
    return js_str(cJSON_GetArrayItem(list_of(cfg), people_count(cfg) - 1), "id");
}

const char *people_other(const cJSON *cfg)
{
    cJSON *p;
    cJSON_ArrayForEach(p, list_of(cfg)) if (strcmp(js_str(p, "id"), people_now(cfg))) return js_str(p, "id");
    return NULL;
}

/* ------------------------------------------------------------------ changes */

static int refused(LangProblem **err, LangProblem *why)
{
    if (err) *err = why;
    else problem_free(why);
    return -1;
}

static int unknown(LangProblem **err) { return refused(err, problem_raw("no such person")); }

/* "Who's Watching?" is asked before anyone is: whether it is stays the TV's, though it's kept with the preferences */
#define TV_PREF "chooseProfile"

int people_use(cJSON *cfg, const char *id, LangProblem **err)
{
    cJSON *to = find(cfg, id), *from = find(cfg, people_now(cfg));
    if (!to) return unknown(err);
    if (to == from) return 0;
    cJSON *asks = cJSON_DetachItemFromObjectCaseSensitive((cJSON *)js_get(cfg, "prefs"), TV_PREF);
    cJSON *mine = cJSON_CreateObject(), *theirs = cJSON_DetachItemFromObjectCaseSensitive(to, "own");
    for (size_t i = 0; i < OWN_COUNT; i++) {
        cJSON *v = cJSON_DetachItemFromObjectCaseSensitive(cfg, OWN[i].key);
        if (v) cJSON_AddItemToObject(mine, OWN[i].key, v);
        v = cJSON_DetachItemFromObjectCaseSensitive(theirs, OWN[i].key);
        if (v) cJSON_AddItemToObject(cfg, OWN[i].key, v);
    }
    cJSON *prefs = (cJSON *)js_get(cfg, "prefs");
    cJSON_DeleteItemFromObjectCaseSensitive(prefs, TV_PREF);
    if (asks) {
        if (!cJSON_IsObject(prefs)) js_set(cfg, "prefs", prefs = cJSON_CreateObject());
        cJSON_AddItemToObject(prefs, TV_PREF, asks);
    }
    cJSON_Delete(theirs);
    if (from) js_set(from, "own", mine);
    else cJSON_Delete(mine); /* (a file someone changed: nobody was in use) */
    js_set((cJSON *)js_get(cfg, "people"), "now", cJSON_CreateString(id));
    return 0;
}

/* The first colour nobody has, else the next in turn */
static int free_color(const cJSON *cfg)
{
    unsigned taken = 0;
    cJSON *p;
    cJSON_ArrayForEach(p, list_of(cfg)) taken |= 1u << color_of(p);
    for (int c = 0; c < PEOPLE_COLORS; c++) if (!(taken & 1u << c)) return c;
    return people_count(cfg) % PEOPLE_COLORS;
}

static cJSON *put(cJSON *cfg, const char *id, const char *name)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", id);
    cJSON_AddStringToObject(p, "name", name);
    cJSON_AddNumberToObject(p, "color", free_color(cfg));
    cJSON_AddItemToArray(list_of(cfg), p);
    return p;
}

static int taken(const cJSON *cfg, const char *id, const char *name)
{
    cJSON *p;
    cJSON_ArrayForEach(p, list_of(cfg)) if (strcmp(js_str(p, "id"), id) && !strcmp(js_str(p, "name"), name)) return 1;
    return 0;
}

int people_add(cJSON *cfg, const char *mine, const char *name, LangProblem **err)
{
    int rc = -1, first = !people_count(cfg);
    char *is = people_name(name), *me = first ? people_name(mine) : NULL;
    if (!*is || (me && !*me)) {
        refused(err, problem_raw(tn("Type a name first")));
    } else if (people_count(cfg) >= PEOPLE_MOST) {
        refused(err, problem("Home+ has room for %d people", PEOPLE_MOST));
    } else if (first ? !strcmp(is, me) : taken(cfg, "", is)) {
        refused(err, problem_raw(tn("Someone here has that name already")));
    } else {
        if (first) {
            cJSON *people = cJSON_CreateObject();
            cJSON_AddStringToObject(people, "now", PEOPLE_FIRST);
            cJSON_AddNumberToObject(people, "last", 1);
            cJSON_AddArrayToObject(people, "list");
            js_set(cfg, "people", people);
            put(cfg, PEOPLE_FIRST, me);
        }
        cJSON *people = (cJSON *)js_get(cfg, "people"), *p;
        int last = js_to_int(js_number_or_0(js_get(people, "last"))); /* (an id isn't used twice: a file of lists has it in its name) */
        cJSON_ArrayForEach(p, list_of(cfg)) if (atoi(js_str(p, "id")) > last) last = atoi(js_str(p, "id"));
        char id[16];
        snprintf(id, sizeof id, "%d", ++last);
        js_set(people, "last", cJSON_CreateNumber(last));
        cJSON *own = cJSON_AddObjectToObject(put(cfg, id, is), "own");
        for (size_t i = 0; i < OWN_COUNT; i++) {
            const cJSON *v = OWN[i].start ? js_get(cfg, OWN[i].key) : NULL;
            if (v) cJSON_AddItemToObject(own, OWN[i].key, cJSON_Duplicate(v, 1));
        }
        rc = 0;
    }
    free(is);
    free(me);
    return rc;
}

int people_rename(cJSON *cfg, const char *id, const char *name, LangProblem **err)
{
    cJSON *p = find(cfg, id);
    if (!p) return unknown(err);
    char *is = people_name(name);
    int rc = 0;
    if (!*is) rc = refused(err, problem_raw(tn("Type a name first")));
    else if (taken(cfg, id, is)) rc = refused(err, problem_raw(tn("Someone here has that name already")));
    else js_set(p, "name", cJSON_CreateString(is));
    free(is);
    return rc;
}

int people_color(cJSON *cfg, const char *id, int color, LangProblem **err)
{
    cJSON *p = find(cfg, id);
    if (!p || color < 0 || color >= PEOPLE_COLORS) return unknown(err);
    js_set(p, "color", cJSON_CreateNumber(color));
    return 0;
}

int people_picture(cJSON *cfg, const char *id, const char *version, LangProblem **err)
{
    cJSON *p = find(cfg, id);
    if (!p) return unknown(err);
    if (*version) js_set(p, "picture", cJSON_CreateString(version));
    else cJSON_DeleteItemFromObjectCaseSensitive(p, "picture");
    return 0;
}

int people_remove(cJSON *cfg, const char *id, LangProblem **err)
{
    cJSON *p = find(cfg, id);
    if (!p || !strcmp(id, people_now(cfg)) || people_count(cfg) < 2) return unknown(err);
    cJSON_Delete(cJSON_DetachItemViaPointer(list_of(cfg), p));
    return 0;
}

/* ------------------------------------------------------------------ whose a sign-in is */

cJSON *people_holder(cJSON *cfg, const char *key, const char *value)
{
    cJSON *p;
    if (!value || !*value) return NULL;
    if (!strcmp(js_str(cfg, key), value)) return cfg;
    cJSON_ArrayForEach(p, list_of(cfg)) {
        cJSON *own = (cJSON *)js_get(p, "own");
        if (!strcmp(js_str(own, key), value)) return own;
    }
    return NULL;
}

void people_put_away(cJSON *cfg, void (*each)(cJSON *own))
{
    cJSON *p;
    cJSON_ArrayForEach(p, list_of(cfg)) {
        cJSON *own = (cJSON *)js_get(p, "own");
        if (cJSON_IsObject(own)) each(own);
    }
}

static unsigned turn;
unsigned people_turn(void) { return turn; }
void people_turned(void) { turn++; }

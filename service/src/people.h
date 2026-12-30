/* Home+'s service: the people of the household, each with their own sign-ins and their own Home+ (settings,
 * Accessibility, the apps' order, the Control Center, the language, the wallpaper). The one in use has theirs where config.json
 * has always had them, at the top, so every module reads them as before, and so does an older Home+; the others' are put
 * away with their name:
 *   "people": {"now": "2", "last": 3, "list": [{"id": "1", "name": "...", "color": 0, "own": {"plex": {...}, ...}}, {"id": "2", ...}]}
 * It's there once a second person is added. These read and change a config, and save nothing: person_*() (parts.c) do. */
#ifndef HOMEPLUS_SVC_PEOPLE_H
#define HOMEPLUS_SVC_PEOPLE_H

#include "cJSON.h"
#include "lang.h"

#define PEOPLE_MOST   6
#define PEOPLE_COLORS 6   /* the launcher has them (PEOPLE_COLOR, people.c) */
#define PEOPLE_FIRST  "1" /* who was here before there was anyone else */

int people_count(const cJSON *cfg);          /* 0 while nobody has been added */
const char *people_now(const cJSON *cfg);    /* the id of the one in use */
cJSON *people_json(const cJSON *cfg);        /* {"now", "list": [{"id", "name", "color", "picture"?}]}: nobody's sign-ins; the caller frees it */

/* A name as it's kept: trimmed, on one line, 24 letters at most; "" if nothing's left. The caller frees it. */
char *people_name(const char *typed);

/* These change cfg. 0, or -1 with *err (the caller frees it) and cfg as it was. */
int people_use(cJSON *cfg, const char *id, LangProblem **err);                  /* what's theirs at the top, what was there put away */
/* Someone new, not in use yet. mine: the name of whoever is here already, wanted with the first one added. They start with
 * Home+ as it is for the one in use, and with that one's Stremio sign-in, which a household shares, and no other. */
int people_add(cJSON *cfg, const char *mine, const char *name, LangProblem **err);
int people_rename(cJSON *cfg, const char *id, const char *name, LangProblem **err);
int people_color(cJSON *cfg, const char *id, int color, LangProblem **err);
int people_picture(cJSON *cfg, const char *id, const char *version, LangProblem **err); /* their own (faces.h); "": none, their initial */
int people_remove(cJSON *cfg, const char *id, LangProblem **err);               /* not the one in use, nor the last */

const char *people_last(const cJSON *cfg);   /* the one added last */
const char *people_other(const cJSON *cfg);  /* the first that isn't in use; NULL: there's none */

/* Where key is value: cfg itself, or what's put away of someone else; NULL if it's nobody's. (For a sign-in's answer that
 * comes once someone else is in use, and for one that two of them have.) */
cJSON *people_holder(cJSON *cfg, const char *key, const char *value);
void people_put_away(cJSON *cfg, void (*each)(cJSON *own)); /* each of the others' */

/* How often another person has come into use since the start: what was asked for before isn't theirs. */
unsigned people_turn(void);
void people_turned(void);

#endif /* HOMEPLUS_SVC_PEOPLE_H */

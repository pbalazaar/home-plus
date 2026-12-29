/* Home+ native: the people of the household, each with their own sign-ins and Continue Watching. The service keeps them
 * (service/src/people.h) and says who there is with who's signed in; here are the circle beside the clock, the names over
 * Continue Watching's row, and Settings -> Accounts -> People. With one person, none of it shows but "Add a Person". */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

#define NAME_Y 198 /* the names, between the row's heading and its cards */
#define NAME_H (S.large_text ? 64 : 56)
#define DISC 40    /* a name's circle, at its left */
#define GAP 14

typedef __typeof__(S.people.who[0]) Person;

/* white letters are read on each of them */
static const struct { const char *name; Uint8 rgb[3]; } COLORS[PEOPLE_MAX] = {
    { TN("Blue"), { 10, 100, 215 } }, { TN("Orange"), { 190, 80, 0 } }, { TN("Green"), { 24, 128, 56 } },
    { TN("Purple"), { 145, 65, 200 } }, { TN("Pink"), { 205, 30, 90 } }, { TN("Teal"), { 0, 122, 138 } },
};

int people_on(void) { return S.people.n > 1; }

static Person *person(const char *id)
{
    for (int i = 0; i < S.people.n; i++)
        if (!strcmp(S.people.who[i].id, id)) return &S.people.who[i];
    return NULL;
}

/* The one in use, or NULL: it's one person's TV */
static Person *current(void) { return people_on() ? person(S.people.now) : NULL; }

const char *people_name(void)
{
    const Person *p = current();
    return p ? p->name : "";
}

/* Their place among the names */
int people_index(void)
{
    const Person *p = current();
    return p ? (int)(p - S.people.who) : 0;
}

/* ------------------------------------------------------------------ whose it all is */

/* Another person came into use: what's on show and was theirs goes, and what's still on its way for them is dropped as it
 * comes (S.people.turn, S.signin_gen, S.watch.asked). */
static void turned(void)
{
    S.people.turn++;
    S.accounts_known = 0;
    S.signin_gen++;
    S.media_poll = S.trakt_poll = S.youtube_poll = 0;
    S.rail_req = SRC_NONE;
    App *yt = app_by_id(YOUTUBE_APP); /* its Top Shelf has their subscriptions; other apps' have nothing of anyone's */
    if ((S.rail_source > SRC_NONE && S.rail_source < SRC_COUNT) || (yt && S.rail_source == SRC_FEATURED && !strcmp(S.rail_app, yt->id))) {
        S.rail_source = SRC_NONE;
        S.rail_sig[0] = 0;
        rail_clear();
        rail_focus(0);
        if (S.zone == ZONE_RAIL) S.zone = ZONE_GRID;
    }
    if (yt) yt->feat = yt->feat_subs = 0;
    watch_turned();
}

/* ...and what's the new one's is asked for */
static void ask_all(void)
{
    rail_request(SRC_STREMIO);
    if (want_source() > SRC_STREMIO) rail_request(want_source());
    watch_again();
}

/* Who there is, as the service says it in "people" */
void people_read(const cJSON *o)
{
    cJSON *all = cJSON_GetObjectItem(o, "people"), *v;
    if (!all) return;
    for (int i = 0; i < S.people.n; i++) tex_free(&S.people.who[i].tex), tex_free(&S.people.who[i].letter);
    S.people.n = 0;
    snprintf(S.people.now, sizeof S.people.now, "%s", jstr(all, "now"));
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(all, "list")) {
        if (S.people.n >= PEOPLE_MAX) break;
        Person *p = &S.people.who[S.people.n++];
        memset(p, 0, sizeof *p);
        snprintf(p->id, sizeof p->id, "%s", jstr(v, "id"));
        text_fmt(p->name, sizeof p->name, "%s", jstr(v, "name"));
        int color = (int)jnum(v, "color");
        p->color = color >= 0 && color < PEOPLE_MAX ? color : 0;
    }
    if (S.watch.name >= S.people.n) S.watch.name = S.people.n ? S.people.n - 1 : 0;
    if (!people_on()) S.watch.names = 0;
}

/* The event "people": someone was added, renamed or removed, or another is in use. While something Home+ asked for itself is
 * on its way, that answer comes first. */
void people_changed(void)
{
    if (S.people.busy) S.people.again = 1;
    else net_get_json("/api/accounts", TAG_ACCOUNTS, 1, ++S.people.asked);
}

static void post(const char *what, const char *id, int color)
{
    char body[64];
    if (color >= 0) snprintf(body, sizeof body, "{\"id\":\"%s\",\"color\":%d}", id, color);
    else snprintf(body, sizeof body, "{\"%s\":\"%s\"}", what, id);
    S.people.busy = 1;
    net_post_for("/api/people", body, TAG_PEOPLE, 0, ++S.people.asked);
}

/* Someone picked: their name is lit at once, and their lists come once the service has their sign-ins in place. Another
 * picked meanwhile waits for that. */
void people_use(const char *id)
{
    if (!person(id) || !strcmp(id, S.people.now)) return;
    snprintf(S.people.now, sizeof S.people.now, "%s", id);
    turned();
    snprintf(S.people.pick, sizeof S.people.pick, "%s", id);
    if (!S.people.busy) post("use", id, -1);
}

/* Sheets that say who there is, made again where they are */
static void sheets_again(int saved)
{
    int page = S.sheet.open ? S.sheet.page : 0;
    if (page == PAGE_KEYS && S.keys_for == KEYS_PERSON) { /* a name came from the phone */
        S.keys_for = SRC_NONE;
        if (S.people.open[0]) settings_page(S.sheet.parent, S.sheet.parent_index);
        else settings_page(PAGE_ACCOUNTS, 0); /* someone new, in use now: their sign-ins are next */
        toast(T("Saved"), 3000);
    } else if (page == PAGE_PEOPLE || page == PAGE_PERSON) {
        settings_page(page, S.sheet.index);
    } else if (saved) {
        accounts_rows();
    }
}

/* o: /api/accounts' answer, or /api/people's, the same */
static void take(const cJSON *o)
{
    const char *now = jstr(cJSON_GetObjectItem(o, "people"), "now");
    if (S.people.now[0] && strcmp(now, S.people.now)) turned();
    int news = !S.accounts_known;
    if (news) accounts_read(o);
    else people_read(o);
    if (news) ask_all();
    else if (S.watch.again) watch_again();
    sheets_again(1);
}

/* A question about an event (index 1): /api/accounts said who there is */
void people_answer(Result *r)
{
    if (r->generation != S.people.asked || S.people.busy) return;
    cJSON *o = r->status == 200 && r->body ? cJSON_Parse(r->body) : NULL;
    if (o) take(o);
    cJSON_Delete(o);
}

void on_people(Result *r)
{
    if (r->generation != S.people.asked) return;
    cJSON *o = r->status == 200 && r->body ? cJSON_Parse(r->body) : NULL;
    char pick[sizeof S.people.pick];
    snprintf(pick, sizeof pick, "%s", S.people.pick);
    int again = S.people.again;
    S.people.busy = S.people.again = 0;
    S.people.pick[0] = 0;
    if (o && pick[0] && strcmp(pick, jstr(cJSON_GetObjectItem(o, "people"), "now")) && person(pick)) {
        snprintf(S.people.pick, sizeof S.people.pick, "%s", pick); /* another was picked since: theirs, not this one's */
        S.people.again = again;
        post("use", pick, -1);
    } else if (o) {
        take(o);
        if (again) people_changed();
    } else {
        toast(T("Couldn\xE2\x80\x99t save that"), 3500);
        people_changed(); /* (what's true) */
    }
    cJSON_Delete(o);
}

/* ------------------------------------------------------------------ Settings -> Accounts -> People */

/* Accounts' own row for them: who's in use, or the way to a second one */
void people_row(void)
{
    if (!S.accounts_known && !S.people.now[0]) return;
    if (people_on()) settings_line(T("People"), people_name(), ACT_PEOPLE, ACCOUNT_PEOPLE, 1, T("Whose accounts these are, and who else is here."));
    else settings_line(T("Add a Person"), "", ACT_PERSON_NAME, ACCOUNT_PEOPLE, 1, T("With their own accounts and their own Continue Watching."));
}

void people_page(int page, int index)
{
    Person *p = person(S.people.open);
    if (page == PAGE_PERSON && p) {
        sheet_open(p->name);
        S.sheet.wide = 1;
        if (strcmp(p->id, S.people.now)) settings_row(T("Use Their Accounts"), "", ACT_PERSON_USE, 0, 0, 0);
        settings_row(T("Change Name"), "", ACT_PERSON_NAME, 1, 1, 0);
        settings_row(T("Colour"), T(COLORS[p->color].name), ACT_PERSON_COLOR, 0, 0, 0);
        settings_row(T("Remove"), "", ACT_PERSON_REMOVE, 0, 1, 1);
        sheet_add(T("Done"), ACT_UP, 0, 0);
        S.sheet.page = PAGE_PERSON;
        S.sheet.parent = PAGE_PEOPLE;
        S.sheet.parent_index = (int)(p - S.people.who);
    } else if (!people_on()) { /* (the others are gone) */
        settings_page(PAGE_ACCOUNTS, 0);
        return;
    } else {
        if (page == PAGE_PERSON) index = 0;
        sheet_open(T("People"));
        sheet_body(T("Everyone has their own accounts and their own Continue Watching.\nApps and settings are shared."));
        for (int i = 0; i < S.people.n; i++)
            sheet_add_choice(S.people.who[i].name, ACT_PERSON, 0, S.people.who[i].id, !strcmp(S.people.who[i].id, S.people.now));
        if (S.people.n < PEOPLE_MAX) sheet_add(T("Add a Person"), ACT_PERSON_NAME, 0, 0);
        sheet_add(T("Done"), ACT_UP, 0, 0);
        S.sheet.page = PAGE_PEOPLE;
        S.sheet.parent = PAGE_ACCOUNTS;
    }
    if (index > 0 && index < S.sheet.n) S.sheet.index = index;
}

void people_action(Action act, int arg, const char *id)
{
    Person *p = person(S.people.open);
    char text[200];
    switch (act) {
    case ACT_PEOPLE:
        settings_page(PAGE_PEOPLE, 0);
        break;
    case ACT_PERSON:
        snprintf(S.people.open, sizeof S.people.open, "%s", id);
        settings_page(PAGE_PERSON, 0);
        break;
    case ACT_PERSON_USE:
        if (p) people_use(p->id);
        settings_page(PAGE_ACCOUNTS, 0);
        break;
    case ACT_PERSON_NAME: /* typed on a phone (1: another name for this one) */
        if (!arg || arg == ACCOUNT_PEOPLE) S.people.open[0] = 0;
        S.keys_for = KEYS_PERSON;
        snprintf(text, sizeof text, "{\"for\":\"person\",\"id\":\"%s\"}", S.people.open);
        net_post("/api/keys/open", text, TAG_KEYS);
        settings_again();
        break;
    case ACT_PERSON_COLOR:
        if (p && !S.people.busy) {
            p->color = (p->color + (arg < 0 ? PEOPLE_MAX - 1 : 1)) % PEOPLE_MAX;
            post("color", p->id, p->color);
        }
        settings_again();
        break;
    case ACT_PERSON_REMOVE:
        if (!p) break;
        if (!arg) { /* asks first */
            text_fmt(text, sizeof text, T("Remove %s?"), p->name);
            sheet_open(text);
            sheet_body(T("Their sign-ins leave this TV. Their accounts stay as they are."));
            sheet_add(T("Remove"), ACT_PERSON_REMOVE, 1, 1);
            sheet_add(T("Cancel"), ACT_UP, 0, 0);
            S.sheet.index = 1; /* Cancel first, so a stray OK keeps them */
            S.sheet.page = PAGE_CONFIRM;
            S.sheet.parent = PAGE_PERSON;
            S.sheet.parent_index = S.at_index;
            break;
        }
        if (!S.people.busy) post("remove", p->id, -1);
        settings_page(PAGE_PEOPLE, 0); /* (made again as the answer comes) */
        break;
    default: break;
    }
}

/* ------------------------------------------------------------------ on screen */

/* Their circle, with the first letter of their name, d wide around cx, cy */
static void disc(Person *p, float cx, float cy, float d, Uint8 a)
{
    const Uint8 *c = COLORS[p->color].rgb;
    if (!p->letter) {
        char first[8];
        first_letter(p->name, first, sizeof first);
        p->letter = text_render(S.f_semi, 34, first, 0, &p->lw, &p->lh);
    }
    r_shape(cx - d / 2, cy - d / 2, d, d, d / 2, c[0], c[1], c[2], a, 0, 1, 1);
    float k = d / 56, w = p->lw * k, h = p->lh * k;
    r_image(p->letter, cx - w / 2, cy - h / 2, w, h, 255, 255, 255, a, 0);
}

/* The circle beside the clock, of whoever's in use: 0, there's one person only (draw.c draws its own). lit: 1 with the focus */
int people_circle(float cx, float cy, float d, Uint8 a, float lit)
{
    Person *p = current();
    if (!p) return 0;
    disc(p, cx, cy, d, a);
    if (lit > 0.01f) r_shape(cx - d / 2, cy - d / 2, d, d, d / 2, 255, 255, 255, (Uint8)(a * lit), 4, 1, 1);
    return 1;
}

/* Each name's texture; the row's width */
static float names_make(void)
{
    static int size;
    float w = -GAP;
    if (size != S.large_text) {
        for (int i = 0; i < S.people.n; i++) tex_free(&S.people.who[i].tex);
        size = S.large_text;
    }
    int room = 1740 / S.people.n - DISC - 46;
    for (int i = 0; i < S.people.n; i++) {
        Person *p = &S.people.who[i];
        if (!p->tex) p->tex = text_fit(S.f_medium, HINT_BIG, HINT_PX - 4, p->name, room < 260 ? room : 260, &p->w, &p->h);
        w += DISC + 32 + p->w + GAP;
    }
    return w;
}

/* Where name i is, in the row's middle */
static float name_x(int i, float *w)
{
    float x = (W - names_make()) / 2;
    for (int k = 0; k < i; k++) x += DISC + 32 + S.people.who[k].w + GAP;
    *w = DISC + 32 + S.people.who[i].w;
    return x;
}

/* The name under the pointer, or -1 */
int people_at(int mx, int my)
{
    float w;
    if (!people_on() || my < NAME_Y || my >= NAME_Y + NAME_H) return -1;
    for (int i = 0; i < S.people.n; i++) {
        float x = name_x(i, &w);
        if (mx >= x && mx < x + w) return i;
    }
    return -1;
}

/* Everyone's names, over the cards: the one in use on a plate, the one in focus on a white one */
void people_draw(float t)
{
    if (!people_on()) return;
    for (int i = 0; i < S.people.n; i++) {
        Person *p = &S.people.who[i];
        float w, x = name_x(i, &w), y = NAME_Y, h = NAME_H;
        int focus = S.watch.names && S.watch.name == i, now = !strcmp(p->id, S.people.now);
        Uint8 a = (Uint8)(255 * t), ink = focus ? 28 : 255;
        if (focus) r_shape(x, y, w, h, h / 2, 245, 245, 247, a, 0, 1, 1);
        else if (now) r_shape(x, y, w, h, h / 2, 255, 255, 255, (Uint8)(a * (S.high_contrast ? 0.35f : 0.2f)), 0, 1, 1);
        if (focus && S.strong_focus) r_shape(x - 9, y - 9, w + 18, h + 18, h / 2 + 9, 255, 255, 255, a, 5, 1, 1);
        disc(p, x + 8 + DISC / 2.0f, y + h / 2, DISC, a);
        r_image(p->tex, x + 8 + DISC + 10, y + (h - p->h) / 2, p->w, p->h, ink, ink, ink,
                focus || now || S.high_contrast ? a : (Uint8)(TEXT_SECONDARY * t), 0);
    }
}

/* Home+ native: the people of the household, each with their own sign-ins, Continue Watching and Home+ as they've made
 * it. The service keeps them (service/src/people.h) and says who there is with who's signed in; here are their pictures, "Who's Watching?" and
 * Settings -> Accounts -> Profiles. Picking one is as on an Apple TV: a tab of the Control Center (cc.c, cc_list.c), and that
 * question as the TV comes on. With one person, none of it shows but "Add Profile". */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

#define TOLD_MS 2800  /* how long the top bar says a name after a switch */
#define FACE 196      /* "Who's Watching?": a picture, */
#define FACE_PITCH 264 /* from one to the next, */
#define FACE_SMALL 64 /* a picture of their own as large as the top bar and the list draw one, */
#define FACE_LARGE 224 /* ...and that question, on the one in focus */
#define FACE_Y 540    /* and their centre line */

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

/* The one in use (also when they're the only one left), or NULL: nobody has a profile */
static Person *current(void) { return person(S.people.now); }

const char *people_name(void)
{
    const Person *p = current();
    return p ? p->name : "";
}

int people_index(void)
{
    const Person *p = current();
    return p ? (int)(p - S.people.who) : -1;
}

/* ------------------------------------------------------------------ whose it all is */

/* Another person came into use: what's on show and was theirs goes, and what's still on its way for them is dropped as it
 * comes (S.people.turn, S.signin_gen). */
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
    /* Home+ is as they've made it: until theirs is in, nothing done here is saved as their layout (save_layout) */
    S.layout_loaded = S.moving = S.access_pending = 0;
    S.people.mine++;
    S.wall_req++;
    S.cc.shown = S.cc.asked;
    if (S.zone != ZONE_TOP || !S.cc.open) S.zone = ZONE_GRID; /* (on the same app, if it's in their first row too: parse_layout) */
}

void prefs_ask(void) { net_get_json("/api/prefs", TAG_PREFS, 0, S.people.mine); }
void layout_ask(void) { net_get_json("/api/layout", TAG_LAYOUT, 0, S.people.mine); }

/* ...and what's the new one's is asked for */
static void ask_all(void)
{
    S.people.mine++;
    S.access_pending = 0; /* (its answer would be to an earlier question) */
    prefs_ask();
    layout_ask();
    apps_ask(); /* (with their wallpaper, and their inputs' row) */
    language_ask();
    cc_ask(CC_QUIET);
    for (int i = 0; i < S.napps; i++) if (S.apps[i].feat) S.apps[i].feat_refresh = 1; /* (what's shown for an app is a setting) */
    rail_request(SRC_STREMIO);
    if (want_source() > SRC_STREMIO) rail_request(want_source());
}

static void face_ask(Person *p, int large)
{
    char path[64];
    int size = large ? FACE_LARGE : FACE_SMALL;
    snprintf(path, sizeof path, "/face/%s/%s", p->id, p->picture);
    if (!large) p->face_state = 1, p->face_gen = ++S.people.faces;
    net_get_image(path, TAG_FACE, large, p->face_gen, 0, size, size, PRIO_NOW);
}

/* The large ones, for as long as "Who's Watching?" is there; the small ones stand in until they're in */
static void faces_large(int on)
{
    for (int i = 0; i < S.people.n; i++) {
        Person *p = &S.people.who[i];
        if (on && p->picture[0] && p->face_state != 3 && !p->face_big) face_ask(p, 1);
        if (on || !p->picture[0]) continue;
        net_drop(TAG_FACE, 1, p->face_gen);
        tex_free(&p->face_big);
    }
}

/* One asked for at a version from before is nobody's now (1: the screen may change) */
int on_face(Result *r)
{
    for (int i = 0; i < S.people.n; i++) {
        Person *p = &S.people.who[i];
        if (!p->picture[0] || p->face_gen != r->generation) continue;
        if (r->index) {
            if (!S.people.choosing) return 0;
            tex_free(&p->face_big);
            p->face_big = result_tex(r);
        } else {
            tex_free(&p->face);
            p->face = result_tex(r);
            p->face_state = p->face ? 2 : 3;
        }
        return 1;
    }
    return 0;
}

/* Who there is, as the service says it in "people". A picture that's still theirs stays on show. */
void people_read(const cJSON *o)
{
    cJSON *all = cJSON_GetObjectItem(o, "people"), *v;
    if (!all) return;
    Person old[PEOPLE_MAX];
    int had = S.people.n;
    memcpy(old, S.people.who, sizeof old);
    for (int i = 0; i < S.people.n; i++) {
        Person *p = &S.people.who[i];
        tex_free(&p->tex), tex_free(&p->big), tex_free(&p->letter), tex_free(&p->initial);
    }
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
        snprintf(p->picture, sizeof p->picture, "%s", jstr(v, "picture"));
        for (int i = 0; i < had && p->picture[0]; i++) {
            Person *o = &old[i];
            if (strcmp(o->id, p->id) || strcmp(o->picture, p->picture)) continue;
            p->face = o->face, p->face_big = o->face_big, p->face_state = o->face_state, p->face_gen = o->face_gen;
            o->face = o->face_big = NULL, o->picture[0] = 0;
        }
    }
    for (int i = 0; i < had; i++) {
        if (old[i].picture[0]) net_drop(TAG_FACE, -1, old[i].face_gen);
        tex_free(&old[i].face), tex_free(&old[i].face_big);
    }
    for (int i = 0; i < S.people.n; i++) { /* (one that couldn't be had is tried again) */
        Person *p = &S.people.who[i];
        if (p->picture[0] && (!p->face_state || p->face_state == 3)) face_ask(p, 0);
        if (p->picture[0] && S.people.choosing && !p->face_big) face_ask(p, 1);
    }
    if (S.people.index > S.people.n) S.people.index = S.people.n;
    if (S.cc.list == CC_LIST_PEOPLE) cc_list_texts();
    S.people.asks = (int)jnum(all, "choose");
    choose_ask();
}

/* The event "people": someone was added, renamed or removed, or another is in use. While something Home+ asked for itself is
 * on its way, that answer comes first. */
void people_changed(void)
{
    if (S.people.busy) S.people.again = 1;
    else net_get_json("/api/accounts", TAG_ACCOUNTS, 1, ++S.people.asked);
}

static void send(const char *body)
{
    S.people.busy = 1;
    net_post_for("/api/people", body, TAG_PEOPLE, 0, ++S.people.asked);
}

static void post(const char *what, const char *id, int color)
{
    char body[64];
    if (color >= 0) snprintf(body, sizeof body, "{\"id\":\"%s\",\"color\":%d}", id, color);
    else snprintf(body, sizeof body, "{\"%s\":\"%s\"}", what, id);
    send(body);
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
        if (S.people.first_setup) settings_page(PAGE_PEOPLE, 0);
        else if (S.people.open[0]) settings_page(S.sheet.parent, S.sheet.parent_index);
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
    if (people_on()) {
        settings_line(T("Profiles"), people_name(), ACT_PEOPLE, ACCOUNT_PEOPLE, 1, T("Whose accounts these are, and who else is here."));
        settings_line(T("Choose Profile on Wake"), S.people.no_choice ? T("Off") : T("On"), ACT_PERSON_CHOICE, 0, 0,
                      T("Asks who\xE2\x80\x99s watching when the TV comes on."));
    }
    else settings_line(T("Add Profile"), "", ACT_PERSON_NAME, ACCOUNT_PEOPLE, 1, T("With their own accounts, settings and Continue Watching."));
}

void people_page(int page, int index)
{
    Person *p = person(S.people.open);
    if (page == PAGE_PERSON && p) {
        sheet_open(p->name);
        S.sheet.wide = 1;
        if (strcmp(p->id, S.people.now)) settings_row(T("Switch to This Profile"), "", ACT_PERSON_USE, 0, 0, 0);
        settings_row(T("Name and Picture"), "", ACT_PERSON_NAME, 1, 1, 0);
        if (p->picture[0]) settings_row(T("Remove Picture"), "", ACT_PERSON_NO_PICTURE, 0, 0, 0); /* (their initial, on a colour) */
        else settings_row(T("Colour"), T(COLORS[p->color].name), ACT_PERSON_COLOR, 0, 0, 0);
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
        sheet_open(T("Profiles"));
        sheet_body(T("Everyone has their own accounts, apps, look and settings.\nThe Home button and the TV\xE2\x80\x99s own settings are shared."));
        for (int i = 0; i < S.people.n; i++)
            sheet_add_choice(S.people.who[i].name, ACT_PERSON, 0, S.people.who[i].id, !strcmp(S.people.who[i].id, S.people.now));
        if (S.people.n < PEOPLE_MAX) sheet_add(T("Add Profile"), ACT_PERSON_NAME, 0, 0);
        sheet_add(T("Done"), ACT_UP, 0, 0);
        S.sheet.page = PAGE_PEOPLE;
        S.sheet.parent = S.people.first_setup ? 0 : PAGE_ACCOUNTS; /* (Done goes to the home screen then) */
    }
    if (index > 0 && index < S.sheet.n) S.sheet.index = index;
}

/* The phone's page for a name: S.people.open's, or someone new's */
static void name_page(void)
{
    char body[64];
    S.keys_for = KEYS_PERSON;
    snprintf(body, sizeof body, "{\"for\":\"person\",\"id\":\"%s\"%s}", S.people.open, S.people.first_setup ? ",\"stay\":true" : "");
    net_post("/api/keys/open", body, TAG_KEYS);
}

/* Add Profile, from the home screen: its page goes back there */
void people_add(void)
{
    S.people.first_setup = 0;
    S.people.open[0] = 0;
    S.at_page = S.at_index = 0;
    name_page();
}

/* Add Family Profiles, at the end of the first setup: the same page, then who there is, to add another */
void people_first(void)
{
    S.people.open[0] = 0;
    S.at_page = S.at_index = 0;
    S.people.first_setup = 1;
    name_page();
}

void people_action(Action act, int arg, const char *id)
{
    Person *p = person(S.people.open);
    char text[200], body[64];
    switch (act) {
    case ACT_PEOPLE:
        S.people.first_setup = 0;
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
    case ACT_PERSON_CHOICE:
        S.people.no_choice = !S.people.no_choice;
        net_post("/api/prefs", S.people.no_choice ? "{\"chooseProfile\":false}" : "{\"chooseProfile\":true}", 0);
        settings_again();
        break;
    case ACT_PERSON_NAME: /* typed on a phone (1: another name for this one) */
        if (!arg || arg == ACCOUNT_PEOPLE) S.people.open[0] = 0;
        if (arg == ACCOUNT_PEOPLE) S.people.first_setup = 0;
        name_page();
        settings_again();
        break;
    case ACT_PERSON_COLOR:
        if (p && !S.people.busy) {
            p->color = (p->color + (arg < 0 ? PEOPLE_MAX - 1 : 1)) % PEOPLE_MAX;
            post("color", p->id, p->color);
        }
        settings_again();
        break;
    case ACT_PERSON_NO_PICTURE:
        if (p && !S.people.busy) {
            snprintf(body, sizeof body, "{\"id\":\"%s\",\"picture\":false}", p->id);
            send(body);
        }
        break; /* (the page is made again as the answer comes) */
    case ACT_PERSON_REMOVE:
        if (!p) break;
        if (!arg) { /* asks first */
            text_fmt(text, sizeof text, T("Remove %s?"), p->name);
            sheet_open(text);
            sheet_body(T("Their sign-ins and settings leave this TV. Their accounts stay as they are."));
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

/* A person's picture: their own, or as tvOS makes one, the first letter of the name on their colour, lit from above; d wide around cx, cy.
 * i: their place; -1, nobody has a profile: a figure; S.people.n: a plus, for someone new. */
void people_picture(int i, float cx, float cy, float d, Uint8 a)
{
    static Tex *shade;
    float x = cx - d / 2, y = cy - d / 2;
    if (i < 0 || i >= S.people.n) {
        r_shape(x, y, d, d, d / 2, 112, 114, 124, a, 0, 1, 1);
        float is = d * (i < 0 ? 0.66f : 0.5f);
        r_image(cc_glyph(i < 0 ? ICON_PERSON : ICON_PLUS, d > 100), cx - is / 2, cy - is * (i < 0 ? 0.54f : 0.5f), is, is, 255, 255, 255, a, 0); /* (the figure lies a little low in its glyph) */
        return;
    }
    Person *p = &S.people.who[i];
    const Uint8 *c = COLORS[p->color].rgb;
    int large = d > 100;
    if (p->picture[0] && p->face_state != 3) {
        const Tex *face = large && p->face_big ? p->face_big : p->face;
        if (face) r_image(face, x, y, d, d, 255, 255, 255, a, d / 2);
        else r_shape(x, y, d, d, d / 2, c[0], c[1], c[2], a, 0, 1, 1); /* (no letter for the moment it takes) */
        return;
    }
    Tex **t = large ? &p->initial : &p->letter;
    int *w = large ? &p->iw : &p->lw, *h = large ? &p->ih : &p->lh;
    if (!*t) {
        char first[8];
        first_letter(p->name, first, sizeof first);
        *t = text_render(S.f_semi, large ? 92 : 34, first, 0, w, h);
        text_middle(S.f_semi, large ? 92 : 34, first, large ? &p->ix : &p->lx, large ? &p->iy : &p->ly);
    }
    if (!shade) shade = gfx_gradient(1, 0, 1);
    r_shape(x, y, d, d, d / 2, c[0], c[1], c[2], a, 0, 1, 1);
    r_image(shade, x, y, d, d, 255, 255, 255, (Uint8)(a * 0.32f), d / 2);
    float k = d / (large ? FACE : 62), tw = *w * k, th = *h * k;
    r_image(*t, cx - (large ? p->ix : p->lx) * k, cy - (large ? p->iy : p->ly) * k, tw, th, 255, 255, 255, a, 0);
}

/* A switch is said in the top bar for a moment, beside the picture, as tvOS does */
void people_tell(void)
{
    if (people_on()) S.people.told_until = (SDL_GetTicks() + TOLD_MS) | 1;
}

Tex *people_told_name(int *w, int *h)
{
    static int size;
    Person *p = current();
    if (size != S.large_text) {
        for (int i = 0; i < S.people.n; i++) tex_free(&S.people.who[i].tex);
        size = S.large_text;
    }
    if (!p) return NULL;
    if (!p->tex) p->tex = text_fit(S.f_semi, LIST_BIG(26), 26, p->name, 360, &p->w, &p->h);
    *w = p->w, *h = p->h;
    return p->tex;
}

/* What that adds to the top bar's width now */
float people_told(void)
{
    int w, h;
    return S.people.told > 0.004f && people_told_name(&w, &h) ? (w + 14) * fminf(S.people.told, 1) : 0;
}

/* ---- "Who's Watching?": once each time the TV comes on, over the blurred home screen in Recents' place */

/* The service numbers the times the TV came on with more than one person to choose from; one answered isn't asked again.
 * What's being done already goes on, and then nobody's asked this time. */
void choose_ask(void)
{
    if (!S.people.asks || S.people.asks == S.people.answered || S.people.choosing) return;
    if (!people_on() || S.setup != SETUP_DONE || !S.onboarded || S.trial_id[0] || S.moving || S.launching ||
        (S.sheet.open && (S.sheet.locked || S.sheet.page == PAGE_KEYS || S.sheet.page == PAGE_SIGNIN || S.sheet.page == PAGE_SO_CODE))) {
        choose_done();
        return;
    }
    if (S.cc.open) cc_close();
    sw_open_empty();
    S.recents.loading = 0;
    S.people.choosing = 1;
    faces_large(1);
    S.people.index = people_index() < 0 ? 0 : people_index();
}

/* Answered, by a choice or by going on without one */
void choose_done(void)
{
    char body[40];
    if (S.people.choosing) faces_large(0);
    S.people.choosing = 0;
    if (!S.people.asks || S.people.answered == S.people.asks) return;
    S.people.answered = S.people.asks;
    snprintf(body, sizeof body, "{\"chosen\":%d}", S.people.answered);
    net_post("/api/people", body, 0);
}

static int choices(void) { return S.people.n + (S.people.n < PEOPLE_MAX); }

void choose_update(float dt, int *anim)
{
    Uint32 now = SDL_GetTicks();
    if (S.people.told_until && (Sint32)(now - S.people.told_until) >= 0) S.people.told_until = 0;
    spring(&S.people.told, &S.people.told_v, S.people.told_until && !S.cc.open ? 1.0f : 0.0f, S.reduce_motion ? 0.15f : 0.4f, 1.0f, dt, anim);
    if (!S.people.choosing) return;
    for (int i = 0; i < choices(); i++) {
        Person *p = i < S.people.n ? &S.people.who[i] : NULL;
        spring(p ? &p->s : &S.people.add_s, p ? &p->sv : &S.people.add_v, i == S.people.index ? 1.0f : 0.0f, 0.35f, 0.75f, dt, anim);
    }
}

void choose_key(SDL_Keycode k)
{
    int to = S.people.index + (k == SDLK_RIGHT) - (k == SDLK_LEFT);
    if (to >= 0 && to < choices()) S.people.index = to;
}

void choose_ok(void)
{
    if (!S.recents.open) return;
    S.recents.open = 0; /* (animates out: sw_update clears it) */
    if (S.people.index >= S.people.n) {
        people_add();
        return;
    }
    people_use(S.people.who[S.people.index].id);
    people_tell();
}

const char *choose_says(void)
{
    return S.people.index < S.people.n ? S.people.who[S.people.index].name : T("Add Profile");
}

static float face_x(int i) { return W / 2.0f + (i - (choices() - 1) / 2.0f) * FACE_PITCH; }

int choose_at(int mx, int my)
{
    if (my < FACE_Y - FACE_PITCH / 2 || my >= FACE_Y + FACE_PITCH / 2 + 60) return -1;
    for (int i = 0; i < choices(); i++)
        if (fabsf(mx - face_x(i)) < FACE_PITCH / 2.0f) return i;
    return -1;
}

void draw_choosing(float t)
{
    static Tex *title, *add;
    static int tw, th, aw, ah, size;
    static unsigned seen; /* (made again in another language, or at another size) */
    if (lang_stale(&seen) || size != S.large_text) {
        tex_free(&title), tex_free(&add);
        for (int i = 0; i < S.people.n; i++) tex_free(&S.people.who[i].big);
        size = S.large_text;
    }
    if (!title) title = text_fit(S.f_bold, LIST_BIG(64), 52, T("Who\xE2\x80\x99s Watching?"), 1500, &tw, &th);
    if (!add) add = text_fit(S.f_medium, LIST_BIG(30), 24, T("Add Profile"), FACE_PITCH - 20, &aw, &ah);
    float drop = S.reduce_motion ? 0 : 30 * (1 - t);
    draw_text(title, tw, th, (W - tw) / 2.0f, 300 - th / 2.0f + drop, (Uint8)(255 * t));
    for (int i = 0; i < choices(); i++) {
        Person *p = i < S.people.n ? &S.people.who[i] : NULL;
        float s = p ? p->s : S.people.add_s, g = fminf(fmaxf(s, 0), 1), d = FACE * (1 + 0.14f * s), x = face_x(i), y = FACE_Y + drop;
        if (p && !p->big) p->big = text_fit(S.f_medium, LIST_BIG(30), 30, p->name, FACE_PITCH - 20, &p->bw, &p->bh);
        if (g > 0.01f) {
            r_shadow(x - d / 2, y - d / 2, d, d, d / 2, 34, 18, 0.45f * g * t);
            float ring = d + 16;
            r_shape(x - ring / 2, y - ring / 2, ring, ring, ring / 2, 255, 255, 255, (Uint8)(255 * g * t), S.strong_focus ? 8 : 5, 1, 1);
        }
        people_picture(i, x, y, d, (Uint8)(255 * t));
        Tex *name = p ? p->big : add;
        int w = p ? p->bw : aw, h = p ? p->bh : ah;
        draw_text(name, w, h, x - w / 2.0f, FACE_Y + FACE / 2.0f + 40 + drop, (Uint8)((S.high_contrast ? 255 : TEXT_SECONDARY + (255 - TEXT_SECONDARY) * g) * t));
    }
}

/* Home+ native: the language in use. The service decides it (the TV's menu language, or the one picked in
 * Settings) and says it in /api/status, /api/language and the event "language"; lang.c holds its texts. A change is
 * taken where Home+ is, without starting again: every text it keeps is let go and made again, and what the service
 * words is asked for again (docs/plans/2026-12-09-ui-languages-design.md). */
#include <stdio.h>
#include <string.h>

#include "home.h"

void language_ask(void) { net_get_json("/api/language", TAG_LANGUAGE, 0, 0); }

/* Settings, made again where it is (on the row or the page in focus) */
static void settings_in_place(void)
{
    int parent_index = S.sheet.parent_index;
    settings_page(S.sheet.page, S.sheet.page == PAGE_MAIN ? S.sheet.cat : S.sheet.index);
    S.sheet.parent_index = parent_index;
}

/* Everything said in the language before goes: made again now (a sheet on show), or as it's next drawn. */
static void language_changed(void)
{
    font_prefer_tc(!strcmp(lang_tag(), "zh-Hant"));
    home_texts();
    shelf_language();
    tex_free(&S.cc.edit_hint), tex_free(&S.cc.move_hint), tex_free(&S.cc.no_room), tex_free(&S.cc.reset); /* (made as drawn) */
    cc_problem(NULL);
    if (S.cc.list && S.cc.list != CC_LIST_GALLERY) cc_list_texts();
    else if (S.cc.list) S.cc.list = 0; /* the gallery's names are the service's: back to the controls */
    S.clock_min = -1; /* AM and PM */
    tex_free(&S.toast_tex);
    tex_free(&S.launch_tex); /* (the tile says its name meanwhile) */
    if (S.sheet.open) { /* Settings, the language list, the welcome steps and the set-up screen are made again where they are; others close */
        if (S.sheet.page == PAGE_WELCOME) welcome_page(S.sheet.index);
        else if (S.sheet.page == PAGE_LANGUAGES) {
            int parent = S.sheet.parent, parent_index = S.sheet.parent_index;
            language_list();
            S.sheet.parent = parent;
            S.sheet.parent_index = parent_index;
        }
        else if (S.sheet.page == PAGE_PEOPLE || S.sheet.page == PAGE_PERSON) people_page(S.sheet.page, S.sheet.index);
        else if (S.sheet.page >= PAGE_GUIDE) design_page(S.sheet.page, S.sheet.index);
        else if (S.sheet.split) settings_in_place();
        else if (S.sheet.locked) setup_again();
        else sheet_dismiss();
    }
    if (S.setup != SETUP_DONE) return; /* (set up, Home+ asks for all of it: request_data) */
    /* what the service words, in this language: Live TV's name, the Top Shelf's titles (an app's own as it's next on show), the
     * Control Center's controls, LG's settings, Home's reasons, the release notice */
    apps_ask();
    rail_request(SRC_STREMIO);
    if (want_source() > SRC_STREMIO) rail_request(want_source());
    for (int i = 0; i < S.napps; i++) if (S.apps[i].feat) S.apps[i].feat_refresh = 1;
    cc_ask(CC_QUIET);
    net_get_json("/api/system", TAG_SYSTEM, 0, 0);
    net_get_json("/api/home", TAG_HOME, 0, 0);
    S.updates_poll = 0;
}

/* The tag of the language the service is in: Home+ takes it, if it isn't the one in use already. */
void language_use(const char *tag)
{
    if (lang_use(tag)) language_changed();
}

/* /api/language's answer, to a question or a pick: the language in use, and what Settings lists */
void on_language(Result *r)
{
    cJSON *o = r->status == 200 && r->body ? cJSON_Parse(r->body) : NULL, *v;
    if (!o) {
        if (r->kind == JOB_POST) {
            toast(T("Couldn\xE2\x80\x99t save that"), 3500);
            language_ask(); /* (the Language row said it was picked: it says what is) */
        }
        return;
    }
    char tag[16], was[16];
    int listed = S.nlanguages > 1;
    snprintf(tag, sizeof tag, "%s", jstr(o, "language"));
    snprintf(was, sizeof was, "%s", S.language_picked);
    snprintf(S.language_picked, sizeof S.language_picked, "%s", jstr(o, "choice"));
    S.nlanguages = 0;
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(o, "languages")) {
        if (S.nlanguages >= MAX_LANGUAGES) break;
        __typeof__(S.languages[0]) *l = &S.languages[S.nlanguages++];
        snprintf(l->tag, sizeof l->tag, "%s", jstr(v, "tag"));
        text_fmt(l->name, sizeof l->name, "%s", jstr(v, "name"));
        l->draft = strcmp(jstr(v, "status"), "checked") != 0; /* (no native speaker has read it) */
    }
    cJSON *offer = cJSON_GetObjectItem(o, "offer");
    if (!S.language_offer_done && offer && jstr(offer, "tag")[0] && jstr(offer, "name")[0]) {
        snprintf(S.language_offer_tag, sizeof S.language_offer_tag, "%s", jstr(offer, "tag"));
        text_fmt(S.language_offer_name, sizeof S.language_offer_name, "%s", jstr(offer, "name"));
    } else {
        S.language_offer_tag[0] = S.language_offer_name[0] = 0;
    }
    cJSON_Delete(o);
    if (lang_use(tag)) language_changed();
    else if (S.sheet.open && S.sheet.page == PAGE_WELCOME && S.welcome == WELCOME_HELLO && listed != (S.nlanguages > 1))
        welcome_page(S.sheet.index);
    else if (S.sheet.open && S.sheet.split && (strcmp(was, S.language_picked) || listed != (S.nlanguages > 1)))
        settings_in_place(); /* General: its Language row, and its line */
}

/* A language's own name ("Deutsch"), by its tag; English for one Home+ doesn't list */
const char *language_name(const char *tag)
{
    for (int i = 0; i < S.nlanguages; i++)
        if (!strcmp(S.languages[i].tag, tag)) return S.languages[i].name;
    return "English";
}

static int language_is_draft(const char *tag)
{
    for (int i = 0; i < S.nlanguages; i++)
        if (!strcmp(S.languages[i].tag, tag)) return S.languages[i].draft;
    return 0;
}

/* Settings -> General -> Language: Automatic (the TV's), then each language under its own name, a draft marked as one,
 * a tick on the one picked, which has the focus. While a draft is in use, a note above says so and Report a Wrong Line
 * opens a QR code for the form on GitHub. Back returns to the row (actions.c). */
void language_list(void)
{
    int automatic = !strcmp(S.language_picked, "auto") || !S.language_picked[0];
    int draft = language_is_draft(lang_tag());
    sheet_open(T("Language"));
    S.sheet.page = PAGE_LANGUAGES;
    if (draft) sheet_body(T("This translation is a draft: no native speaker has read it yet."));
    sheet_add_choice(T("Automatic"), ACT_LANGUAGE, 0, "auto", automatic);
    for (int i = 0; i < S.nlanguages; i++) {
        char label[128];
        int on = !automatic && !strcmp(S.language_picked, S.languages[i].tag);
        if (S.languages[i].draft) text_fmt(label, sizeof label, "%s \xC2\xB7 %s", S.languages[i].name, T("Draft"));
        else text_fmt(label, sizeof label, "%s", S.languages[i].name);
        sheet_add_choice(label, ACT_LANGUAGE, 0, S.languages[i].tag, on);
        if (on) S.sheet.index = S.sheet.n - 1;
    }
    if (draft) sheet_add(T("Report a Wrong Line"), ACT_LANGUAGE_REPORT, 0, 0);
    sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
}

/* One picked in that list ("auto": Automatic). The row says so at once; the language comes with the answer. */
void language_pick(const char *tag)
{
    char body[48];
    snprintf(body, sizeof body, "{\"language\":\"%s\"}", tag);
    net_post("/api/language", body, TAG_LANGUAGE);
    snprintf(S.language_picked, sizeof S.language_picked, "%s", tag);
}

/* The one-time offer of a draft matching the TV's language: shared by the welcome step and the notice */
void language_offer_fill(void)
{
    char title[160], use[160];
    text_fmt(title, sizeof title, T("Use Home+ in %s?"), S.language_offer_name);
    text_fmt(use, sizeof use, T("Use %s"), S.language_offer_name);
    sheet_open(title);
    sheet_body(T("Home+ has a draft translation for your TV\xE2\x80\x99s language. No native speaker has read it yet, so some lines may be wrong."));
    sheet_add(use, ACT_LANGUAGE_OFFER, 1, 0);
    sheet_add(T("Keep English"), ACT_LANGUAGE_OFFER, 0, 0);
}

/* Use %s (1) or Keep English / Back (0): remembered by the service so the offer isn't made again */
void language_offer_answer(int use)
{
    char body[64];
    int welcome = S.sheet.open && S.sheet.page == PAGE_WELCOME;
    if (use && S.language_offer_tag[0]) {
        snprintf(body, sizeof body, "{\"language\":\"%s\",\"offered\":true}", S.language_offer_tag);
        snprintf(S.language_picked, sizeof S.language_picked, "%s", S.language_offer_tag);
    } else {
        snprintf(body, sizeof body, "{\"offered\":true}");
    }
    S.language_offer_done = 1;
    S.language_offer_tag[0] = S.language_offer_name[0] = 0;
    net_post("/api/language", body, TAG_LANGUAGE);
    if (welcome) welcome_next();
    else sheet_dismiss();
}

/* On a TV that has Home+ already, show the one-time draft offer once nothing else is on screen */
void language_tick(void)
{
    if (S.offscreen || S.away || S.setup != SETUP_DONE || !S.onboarded) return;
    if (S.language_offer_tag[0] && !S.language_offer_done && !S.sheet.open && !S.cc.open &&
        !S.recents.open && !S.moving && !S.launching && !S.ok_down && !S.idle_stage) {
        language_offer_fill();
        S.sheet.page = PAGE_LANGUAGE_OFFER;
        S.ok_long = 1; /* (a held OK never activates Use) */
    }
}

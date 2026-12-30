/* Home+ native: first run: the service has to be running and elevated (root) before Home+ can list apps. */
#include <stdio.h>
#include <string.h>

#include "home.h"

/* Control Center: TV settings + accounts */
/* ------------------------------------------------------------------ first run */

/* ms gone by since `since`, which is now if it wasn't set */
Uint32 waited(Uint32 *since)
{
    if (!*since) *since = SDL_GetTicks() | 1;
    Sint32 ms = (Sint32)(SDL_GetTicks() - *since);
    return ms > 0 ? (Uint32)ms : 0;
}

void setup_check(void)
{
    waited(&S.setup_since); /* (from the first look on, however long an answer takes) */
    net_get_json("/api/status", TAG_STATUS, 0, 0);
}

/* The screen for the current setup step: plain words, no SSH or service names. */
static void setup_screen(void)
{
    const char *title, *body;
    switch (S.setup) {
    case SETUP_NO_HBC:
        title = T("Homebrew Channel Needed");
        body = T("Home+ runs on rooted LG TVs with the Homebrew Channel installed.\nInstall it, then try again.");
        break;
    case SETUP_DENIED:
        title = T("Couldn\xE2\x80\x99t Get Permission");
        body = T("The Homebrew Channel didn\xE2\x80\x99t give Home+ the access it needs.\nCheck that your TV is rooted and the Homebrew Channel is up to date.");
        break;
    case SETUP_FAILED:
        title = T("Home+ Couldn\xE2\x80\x99t Start");
        body = T("Part of Home+ that runs in the background didn\xE2\x80\x99t respond.\nRestarting the TV usually fixes this.");
        break;
    case SETUP_OLD:
        title = T("Uninstall the Old Home+");
        body = T("This Home+ has a new app ID, and the one it replaces is still installed.\n"
                 "Uninstall the old one, com.github.pmiraka.homeplus, then try again.\n"
                 "Not with its Remove Home+: that deletes your settings and sign-ins.");
        break;
    case SETUP_REMOVING:
        title = T("Removing Home+\xE2\x80\xA6");
        body = T("Turning off the Home button takeover and clearing Home+\xE2\x80\x99s settings.");
        break;
    default:
        title = T("Setting Up Home+");
        body = T("Getting Home+ ready. The first time takes a few seconds.");
    }
    sheet_open(title);
    sheet_body(body);
    S.sheet.locked = 1;
    if (S.setup == SETUP_NO_HBC || S.setup == SETUP_DENIED || S.setup == SETUP_FAILED || S.setup == SETUP_OLD)
        sheet_add(T("Try Again"), ACT_SETUP_RETRY, 0, 0);
}

void setup_set(int state)
{
    int changed = state != S.setup;
    S.setup = state;
    if (state == SETUP_DONE) {
        if (S.sheet.open && S.sheet.locked) sheet_dismiss();
        return;
    }
    /* "Setting up" steps share one screen: only redraw it when the words change */
    int working = state == SETUP_STARTING || state == SETUP_ELEVATING || state == SETUP_RESTARTING;
    if (changed && !(working && S.sheet.open && S.sheet.locked && S.sheet.n == 0)) setup_screen();
}

void set_home_mode(const char *mode, int asked)
{
    char body[96];
    snprintf(body, sizeof body, "{\"mode\":\"%s\"%s%s}", mode, asked ? ",\"asked\":true" : "",
             S.onboarded ? "" : ",\"onboarded\":false"); /* the welcome steps' Home question: they aren't done yet */
    net_post("/api/home", body, TAG_HOME_SET);
    snprintf(S.home_mode, sizeof S.home_mode, "%s", mode);
}

void on_status(Result *r)
{
    if (S.setup == SETUP_DONE || S.setup == SETUP_REMOVING) return;
    cJSON *o = r->status == 200 ? cJSON_Parse(r->body) : NULL;
    if (!o) {
        /* nothing answered: start the service (luna starts it on demand) and look again */
        Uint32 looked = waited(&S.setup_since);
        if (looked < 24000) {
            net_wake_service(TAG_WAKE);
            S.setup_retry = (SDL_GetTicks() + LOOK_MS) | 1;
            if (S.setup != SETUP_RESTARTING && looked > 1000) setup_set(SETUP_STARTING); /* (no screen for a moment) */
        } else {
            setup_set(SETUP_FAILED);
        }
        return;
    }
    if (strcmp(jstr(o, "id"), SERVICE_ID)) { /* another service on our port: the old Home+'s (it says no id) */
        cJSON_Delete(o);
        setup_set(SETUP_OLD);
        return;
    }
    int elevated = cJSON_IsTrue(cJSON_GetObjectItem(o, "elevated"));
    snprintf(S.svc_version, sizeof S.svc_version, "%s", jstr(o, "version"));
    S.svc_elevated = elevated;
    snprintf(S.home_mode, sizeof S.home_mode, "%s", jstr(o, "homeMode"));
    S.home_asked = cJSON_IsTrue(cJSON_GetObjectItem(o, "homeAsked"));
    S.tmdb_configured = cJSON_IsTrue(cJSON_GetObjectItem(o, "tmdbConfigured"));
    cJSON *ob = cJSON_GetObjectItem(o, "onboarded");
    S.onboarded = ob ? cJSON_IsTrue(ob) : S.home_asked;
    char language[16]; /* the one the service is in: the file it wrote may be older than this start */
    snprintf(language, sizeof language, "%s", jstr(o, "language"));
    cJSON_Delete(o);
    language_use(language);
    if (elevated) {
        setup_set(SETUP_DONE);
        request_data();
        if (!S.onboarded) {
            S.welcome = WELCOME_HELLO;
            welcome_page(0);
        }
        return;
    }
    if (S.setup == SETUP_RESTARTING && waited(&S.setup_since) < 9000) {
        S.setup_retry = (SDL_GetTicks() + LOOK_MS) | 1; /* still the old, unelevated process: give it a moment */
        return;
    }
    if (S.elevate_tries++ < 2) {
        setup_set(SETUP_ELEVATING);
        net_luna(HBC_ELEVATE, "{\"id\":\"" SERVICE_ID "\"}", TAG_ELEVATE);
    } else {
        setup_set(SETUP_DENIED);
    }
}

/* The service answered a call on the bus, which waits there until it's up: no need to wait for the next look */
void on_awake(void)
{
    if (!S.setup_retry) return;
    S.setup_retry = 0;
    setup_check();
}

void on_elevate(Result *r)
{
    if (r->status == 200) {
        /* elevated: the running process is still unprivileged, so restart it */
        S.setup_since = 0;
        setup_set(SETUP_RESTARTING);
        net_post("/api/restart", "{}", TAG_RESTART);
        S.setup_retry = (SDL_GetTicks() + LOOK_MS) | 1;
        return;
    }
    const char *out = r->body ? r->body : "";
    fprintf(stderr, "homeplus: elevateService: %s\n", out);
    if (contains_ci(out, "does not exist") || contains_ci(out, "unknown service") || contains_ci(out, "not found") ||
        contains_ci(out, "luna-send: not found") || !*out)
        setup_set(SETUP_NO_HBC);
    else
        setup_set(SETUP_DENIED);
}

/* in another language: the set-up screen on show, made again (not while Home+ is being removed) */
void setup_again(void)
{
    if (S.setup != SETUP_DONE && S.setup != SETUP_REMOVING && S.sheet.open && S.sheet.locked) setup_screen();
}

void setup_retry_now(void)
{
    S.setup_since = S.none_since = 0;
    S.elevate_tries = 0;
    S.setup = SETUP_CHECK;
    setup_screen();
    setup_check();
}

/* ------------------------------------------------------------------ welcome */

/* Language remains optional. Home Chooser owns its own confirmation dialog. */
void welcome_page(int index)
{
    switch (S.welcome) {
    case WELCOME_HELLO:
        S.welcome_access = 0;
        sheet_open(T("Welcome to Home+"));
        sheet_add(T("Get Started"), ACT_WELCOME_NEXT, 0, 0);
        sheet_add(T("Skip Setup"), ACT_WELCOME_SKIP, 0, 0);
        sheet_add(T("Accessibility"), ACT_DESIGN, PAGE_ACCESS, 0);
        if (S.nlanguages > 1) sheet_add(language_name(lang_tag()), ACT_LANGUAGES, 0, 0);
        break;
    case WELCOME_LANGUAGE:
        if (!S.language_offer_tag[0]) { welcome_next(); return; }
        language_offer_fill();
        break;
    case WELCOME_HOME:
        sheet_open(T("Home Button"));
        sheet_add("Home+", ACT_HOME_YES, 0, 0);
        if (!strcmp(S.home_mode, "chooser")) sheet_add(T("Not Now"), ACT_WELCOME_NEXT, 0, 0);
        else sheet_add(T("LG Home"), ACT_HOME_NO, 0, 0);
        break;
    case WELCOME_TILES:
        sheet_open(T("Choose your look"));
        for (int l = LOOK_DEFAULT; l <= LOOK_TINTED; l++) sheet_add(T(LOOK_NAME[l]), ACT_ICON_LOOK, l, 0);
        sheet_add(T("Start Using Home+"), ACT_FINISH_LOOK, 0, 0);
        sheet_add(T("Add Family Profiles"), ACT_FINISH_LOOK, 1, 0);
        break;
    default: welcome_finish(); return;
    }
    S.sheet.page = PAGE_WELCOME;
    S.sheet.locked = 1;
    S.sheet.index = index > 0 && index < S.sheet.n ? index : 0;
}

void welcome_next(void)
{
    S.welcome++;
    if (S.welcome == WELCOME_LANGUAGE && (!S.language_offer_tag[0] || S.language_offer_done)) S.welcome++;
    S.preview_look = S.icon_look;
    welcome_page(S.welcome == WELCOME_TILES ? S.icon_look : 0);
}

/* done, or skipped: it isn't shown again */
void welcome_finish(void)
{
    S.onboarded = 1;
    S.language_offer_done = 1; /* (skipping welcome doesn't immediately pop up the draft notice) */
    net_post("/api/home", "{\"onboarded\":true}", 0);
    sheet_dismiss();
}

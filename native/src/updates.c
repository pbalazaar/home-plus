/* Home+ release notices. The service checks releases; the launcher opens the store. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "home.h"

typedef struct {
    char version[48], current[48], phase[24];
    char title[160], summary[400], message[400];
    int prompt, automatic;
} UpdateState;

#define UPDATES_AGAIN_MS (15 * 60 * 1000) /* (the service says when there's news) */
#define HOMECRAFT_APP "io.github.mbenitez343.homecraft"

static UpdateState U;
/* kept: the release this run shows no more notices for (kept, or the store opened for it) */
static char shown_version[48], kept[48];
static int shown_generation; /* the app list the store button was made from */
static int pending, getting, generation, valid, update_view_dirty, about_view_dirty;
static int news; /* updates_changed() since the state was last asked for */
static int busy(void) { return !strcmp(U.phase, "checking"); }

static void text(char *out, size_t size, cJSON *object, const char *key)
{
    const char *value = jstr(object, key);
    if (strlen(value) >= size) out[0] = 0;
    else {
        text_fmt(out, size, "%s", value);
        for (char *p = out; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
    }
}

static void page(void)
{
    sheet_open(!strcmp(U.phase, "checking") ? T("Checking for Home+ Updates") :
               !strcmp(U.phase, "error") ? T("Home+ Update Status") : U.title[0] ? U.title : T("Home+ Updates"));
    S.sheet.page = PAGE_UPDATES;
    char versions[300], body[1200];
    const char *current = U.current[0] ? U.current : S.svc_version;
    if (U.version[0]) text_fmt(versions, sizeof versions, T("Installed %s  >  Available %s"), current, U.version);
    else text_fmt(versions, sizeof versions, T("Installed %s  >  Available Not checked"), current);
    snprintf(shown_version, sizeof shown_version, "%s", U.version);
    shown_generation = S.generation;
    int ready = !busy() && valid && !strcmp(U.phase, "ready") && shown_version[0];
    App *store = app_by_id(HOMECRAFT_APP);
    int homecraft = store && !store->deleted;
    if (homecraft) {
        /* The service's summary names the Homebrew Channel, even during a recheck. */
        text_fmt(body, sizeof body, "%s\n%s", versions, ready ? T("In Homecraft, choose Home+ and press Update.") : U.message);
    } else text_fmt(body, sizeof body, "%s\n%s\n%s", versions, U.summary, U.message);
    sheet_body(body);
    if (ready && homecraft) {
        char label[160];
        text_fmt(label, sizeof label, T("Open %s"), "Homecraft");
        sheet_add_app(label, ACT_UPDATE_OPEN, HOMECRAFT_APP, 0);
    } else if (ready) sheet_add_app(T("Open Homebrew Channel"), ACT_UPDATE_OPEN, HBC_APP, 0);
    sheet_add(ready ? T("Keep Current Version") : T("Close"), ACT_UPDATE_KEEP, 0, 0);
    if (!pending && !busy()) sheet_add(T("Check Again"), ACT_UPDATE_CHECK, 0, 0);
    /* A held OK that opened this sheet must never activate its first choice. */
    S.ok_long = 1;
}

static void refresh_view(void)
{
    if (S.offscreen || S.away) return;
    if (S.sheet.open) {
        if (S.sheet.page == PAGE_UPDATES && (update_view_dirty || shown_generation != S.generation)) page();
        else if (S.sheet.split && S.sheet.cat_page[S.sheet.cat] == PAGE_ABOUT && about_view_dirty) settings_again();
    }
    update_view_dirty = about_view_dirty = 0;
}

static void post(cJSON *object)
{
    char *json = cJSON_PrintUnformatted(object);
    cJSON_Delete(object);
    if (!json) return;
    pending = 1;
    generation++;
    getting = 0;
    net_post("/api/updates", json, TAG_UPDATE_ACTION);
    free(json);
    S.updates_poll = 0;
}

void updates_keep(void)
{
    if (!pending && !busy() && valid && !strcmp(U.phase, "ready") && shown_version[0]) {
        cJSON *object = cJSON_CreateObject();
        cJSON_AddStringToObject(object, "action", "keep");
        cJSON_AddStringToObject(object, "version", shown_version);
        snprintf(kept, sizeof kept, "%s", shown_version);
        post(object);
    }
    sheet_dismiss();
}

/* Neither store has a link to one app's page, so it opens on its list, and a toast there says
 * what to press. The release isn't kept: its notice is back the next time Home+ starts, if it's still to install. */
void updates_channel(const char *id)
{
    snprintf(kept, sizeof kept, "%s", shown_version);
    sheet_dismiss();
    launch(id, T("Choose Home+ in the list, then press Update"));
}

void updates_open(int check)
{
    page();
    if (check && !pending && !busy()) {
        cJSON *object = cJSON_CreateObject();
        cJSON_AddStringToObject(object, "action", "check");
        post(object);
        snprintf(U.phase, sizeof U.phase, "checking");
        text_fmt(U.message, sizeof U.message, T("Checking for a newer release..."));
        page();
    }
}

void updates_action(Action act, int arg)
{
    (void)arg;
    if (act == ACT_UPDATE_KEEP) { updates_keep(); return; }
    if (act == ACT_UPDATE_CHECK) { updates_open(1); return; }
    if (act != ACT_UPDATE_AUTO || pending) return;
    cJSON *object = cJSON_CreateObject();
    cJSON_AddStringToObject(object, "action", "automatic");
    cJSON_AddBoolToObject(object, "enabled", !S.updates_automatic);
    post(object);
}

void updates_result(Result *result)
{
    if (result->tag == TAG_UPDATES && result->generation != generation) return;
    int was_pending = pending;
    if (result->tag == TAG_UPDATES) getting = 0;
    else pending = 0;
    UpdateState old = U;
    cJSON *object = result->body ? cJSON_Parse(result->body) : NULL;
    valid = result->status == 200 && object && cJSON_IsTrue(cJSON_GetObjectItem(object, "returnValue"));
    if (valid) {
        memset(&U, 0, sizeof U);
#define FIELD(member, key) text(U.member, sizeof U.member, object, key)
        FIELD(version, "upstreamVersion"); FIELD(current, "currentVersion"); FIELD(phase, "phase");
        FIELD(title, "title"); FIELD(summary, "summary"); FIELD(message, "message");
#undef FIELD
        U.prompt = cJSON_IsTrue(cJSON_GetObjectItem(object, "prompt"));
        U.automatic = cJSON_IsTrue(cJSON_GetObjectItem(object, "automatic"));
        S.updates_automatic = U.automatic;
    } else {
        U.prompt = 0;
        snprintf(U.phase, sizeof U.phase, "error");
        text_fmt(U.message, sizeof U.message, "%s", object && jstr(object, "errorText")[0] ? jstr(object, "errorText") : T("The update service did not answer. Check again to retry."));
        if (result->tag == TAG_UPDATE_ACTION) { kept[0] = 0; toast(U.message, 5000); }
    }
    cJSON_Delete(object);
    S.updates_poll = news ? 0 : (SDL_GetTicks() + (busy() ? 1000 : valid ? UPDATES_AGAIN_MS : 60000)) | 1;
    if (was_pending || memcmp(&old, &U, sizeof U)) update_view_dirty = 1;
    if (old.automatic != U.automatic) about_view_dirty = 1;
    refresh_view();
}

/* The service's event: a check has ended, or a choice was made over another app. What's asked for already may be from
 * before that. */
void updates_changed(void)
{
    news = 1;
    getting = 0;
    generation++;
    S.updates_poll = 0;
}

void updates_tick(void)
{
    if (S.offscreen || S.away || S.setup != SETUP_DONE || !S.onboarded) return;
    refresh_view();
    Uint32 now = SDL_GetTicks();
    if (!pending && !getting && (!S.updates_poll || (Sint32)(now - S.updates_poll) >= 0)) {
        getting = 1;
        news = 0;
        S.updates_poll = 0;
        net_get_json("/api/updates", TAG_UPDATES, 0, generation);
    }
    /* A cached release can arrive before the list that tells us which store to open. */
    if (S.napps && valid && U.prompt && !strcmp(U.phase, "ready") && strcmp(kept, U.version) && !pending && !S.sheet.open && !S.cc.open &&
        !S.recents.open && !S.moving && !S.launching && !S.ok_down && !S.idle_stage) page();
}

/* Home+ release notices. The service checks releases; this file only shows state. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "home.h"

typedef struct {
    char version[48], current[48], phase[24], source[32], token[256];
    char title[160], summary[400], notes[600], warning[600], message[400], progress[400];
    int prompt, automatic, preserve, upstream;
} UpdateState;

static UpdateState U;
static char shown_version[48], shown_token[256], kept[48];
static int pending, getting, generation, valid, update_view_dirty, about_view_dirty;
static int busy(void)
{
    return !strcmp(U.phase, "checking") || !strcmp(U.phase, "installing") || !strcmp(U.phase, "recovering");
}

static void text(char *out, size_t size, cJSON *object, const char *key)
{
    const char *value = jstr(object, key);
    if (strlen(value) >= size) out[0] = 0;
    else {
        snprintf(out, size, "%s", value);
        for (char *p = out; *p; p++) if ((unsigned char)*p < 32) *p = ' ';
    }
}

static void page(void)
{
    int candidate = valid && U.version[0] && U.token[0] &&
                    (!strcmp(U.phase, "ready") || !strcmp(U.phase, "conflict") || !strcmp(U.phase, "failed"));
    sheet_open(!strcmp(U.phase, "checking") ? "Checking for Home+ Updates" :
               !strcmp(U.phase, "installing") ? "Updating Home+" :
               !strcmp(U.phase, "recovering") ? "Recovering Home+" :
               !strcmp(U.phase, "error") ? "Home+ Update Status" : U.title[0] ? U.title : "Home+ Updates");
    S.sheet.page = PAGE_UPDATES;
    char body[2400];
    snprintf(body, sizeof body, "Installed %s  >  Available %s\n%s\n%s\n%s\n%s",
             U.current[0] ? U.current : S.svc_version, U.version[0] ? U.version : "Not checked",
             U.summary, !strcmp(U.phase, "ready") && U.notes[0] ? U.notes : U.message[0] ? U.message : U.notes,
             U.preserve ? "Custom changes are preserved in this build." :
             strstr(U.source, "Unknown") ? "Replacing this build discards unverified custom changes." : U.warning,
             busy() && U.progress[0] ? U.progress : busy() ? "Installation continues independently. Home+ reopens when ready." :
             U.upstream ? "Install upstream drops custom code." : "");
    sheet_body(body);
    snprintf(shown_version, sizeof shown_version, "%s", U.version);
    snprintf(shown_token, sizeof shown_token, "%s", U.token);
    sheet_add(busy() || pending || !candidate ? "Close" : "Keep Current Build", ACT_UPDATE_KEEP, 0, 0);
    if (!pending && !busy()) {
        if (candidate) {
            if (U.preserve) sheet_add("Update Now", ACT_UPDATE_INSTALL, 0, 0);
            if (U.upstream) sheet_add("Install Upstream", ACT_UPDATE_INSTALL, 1, 1);
        }
        sheet_add("Check Again", ACT_UPDATE_CHECK, 0, 0);
    }
    /* A held OK that opened this sheet must never activate its first choice. */
    S.ok_long = 1;
}

static void refresh_view(void)
{
    if (S.offscreen || S.away) return;
    if (S.sheet.open) {
        if (S.sheet.page == PAGE_UPDATES && update_view_dirty) page();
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
    if (!pending && !busy() && valid && shown_version[0] && shown_token[0]) {
        cJSON *object = cJSON_CreateObject();
        cJSON_AddStringToObject(object, "action", "keep");
        cJSON_AddStringToObject(object, "version", shown_version);
        snprintf(kept, sizeof kept, "%s", shown_version);
        post(object);
    }
    sheet_dismiss();
}

void updates_open(int check)
{
    page();
    if (check && !pending && !busy()) {
        cJSON *object = cJSON_CreateObject();
        cJSON_AddStringToObject(object, "action", "check");
        post(object);
        snprintf(U.phase, sizeof U.phase, "checking");
        snprintf(U.message, sizeof U.message, "Checking for a newer release...");
        U.preserve = U.upstream = 0;
        page();
    }
}

void updates_action(Action act, int arg)
{
    if (act == ACT_UPDATE_KEEP) { updates_keep(); return; }
    if (pending) return;
    if (act == ACT_UPDATE_CHECK) { updates_open(1); return; }
    cJSON *object = cJSON_CreateObject();
    if (act == ACT_UPDATE_AUTO) {
        cJSON_AddStringToObject(object, "action", "automatic");
        cJSON_AddBoolToObject(object, "enabled", !S.updates_automatic);
    } else if (act == ACT_UPDATE_INSTALL && !busy() && valid && !S.offscreen && !S.away &&
               shown_version[0] && shown_token[0] && !strcmp(shown_version, U.version) && !strcmp(shown_token, U.token) &&
               (arg ? U.upstream : U.preserve)) {
        cJSON_AddStringToObject(object, "action", "install");
        cJSON_AddStringToObject(object, "version", shown_version);
        cJSON_AddStringToObject(object, "confirmation", shown_token);
        cJSON_AddStringToObject(object, "target", arg ? "upstream" : "preserve");
    } else { cJSON_Delete(object); return; }
    post(object);
    if (act == ACT_UPDATE_INSTALL) {
        snprintf(U.phase, sizeof U.phase, "installing");
        snprintf(U.progress, sizeof U.progress, "Verifying the confirmed official release...");
    }
    if (S.sheet.page == PAGE_UPDATES) page();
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
        FIELD(source, "currentSource"); FIELD(token, "confirmation"); FIELD(title, "title"); FIELD(summary, "summary");
        FIELD(notes, "notes"); FIELD(warning, "warning"); FIELD(message, "message"); FIELD(progress, "progress");
#undef FIELD
        U.prompt = cJSON_IsTrue(cJSON_GetObjectItem(object, "prompt"));
        U.preserve = cJSON_IsTrue(cJSON_GetObjectItem(object, "canInstallPreserved"));
        U.upstream = cJSON_IsTrue(cJSON_GetObjectItem(object, "canInstallUpstream"));
        U.automatic = cJSON_IsTrue(cJSON_GetObjectItem(object, "automatic"));
        S.updates_automatic = U.automatic;
    } else {
        U.prompt = U.preserve = U.upstream = 0;
        snprintf(U.phase, sizeof U.phase, "error");
        snprintf(U.message, sizeof U.message, "%s", object && jstr(object, "errorText")[0] ? jstr(object, "errorText") : "The update service did not answer. Check again to retry.");
        if (result->tag == TAG_UPDATE_ACTION) { kept[0] = 0; toast(U.message, 5000); }
    }
    cJSON_Delete(object);
    S.updates_poll = SDL_GetTicks() + (busy() ? 1000 : 60000);
    if (was_pending || memcmp(&old, &U, sizeof U)) update_view_dirty = 1;
    if (old.automatic != U.automatic) about_view_dirty = 1;
    refresh_view();
}

void updates_tick(void)
{
    if (S.offscreen || S.away || S.setup != SETUP_DONE || !S.onboarded) return;
    refresh_view();
    Uint32 now = SDL_GetTicks();
    if (!pending && !getting && (!S.updates_poll || (Sint32)(now - S.updates_poll) >= 0)) {
        getting = 1;
        S.updates_poll = 0;
        net_get_json("/api/updates", TAG_UPDATES, 0, generation);
    }
    if (valid && U.prompt && (!strcmp(U.phase, "ready") || !strcmp(U.phase, "conflict") || !strcmp(U.phase, "failed")) &&
        strcmp(kept, U.version) && !pending && !S.sheet.open && !S.cc.open &&
        !S.recents.open && !S.moving && !S.launching && !S.ok_down && !S.idle_stage) page();
}

/* Home+ native: the apps: the list from the service, your layout (order, hidden), launching and closing them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

/* ------------------------------------------------------------------ items & layout */

/* an input that's in the inputs' row, not the grid: one webOS doesn't list as an app (Live TV) is in neither while the
 * row is off */
static int in_row(const App *a) { return a->input && (!S.inputs_off || !a->listed); }

void rebuild_items(void)
{
    int used[MAX_APPS] = { 0 };
    S.nitems = 0;
    for (int o = 0; o < S.norder; o++) {
        for (int i = 0; i < S.napps; i++) {
            if (!used[i] && !in_row(&S.apps[i]) && !strcmp(S.apps[i].id, S.order[o])) {
                used[i] = 1;
                if (!is_hidden(S.apps[i].id) && !S.apps[i].deleted) S.items[S.nitems++] = i;
            }
        }
    }
    for (int i = 0; i < S.napps; i++) if (!used[i] && !in_row(&S.apps[i]) && !is_hidden(S.apps[i].id) && !S.apps[i].deleted) S.items[S.nitems++] = i;
    int any_hidden = 0;
    for (int i = 0; i < S.napps; i++) if (is_hidden(S.apps[i].id)) any_hidden = 1;
    if (any_hidden) S.items[S.nitems++] = -1;
    if (S.focus >= S.nitems) S.focus = S.nitems > 0 ? S.nitems - 1 : 0;
}

void save_layout(void)
{
    /* order = what's on screen, then hidden apps (their position doesn't matter) */
    S.norder = 0;
    for (int i = 0; i < S.nitems && S.norder < MAX_APPS; i++) if (S.items[i] >= 0) copy_id(S.order[S.norder++], S.apps[S.items[i]].id);
    for (int i = 0; i < S.napps && S.norder < MAX_APPS; i++) if (is_hidden(S.apps[i].id)) copy_id(S.order[S.norder++], S.apps[i].id);

    cJSON *o = cJSON_CreateObject(), *ord = cJSON_AddArrayToObject(o, "order"), *hid = cJSON_AddArrayToObject(o, "hidden");
    for (int i = 0; i < S.norder; i++) cJSON_AddItemToArray(ord, cJSON_CreateString(S.order[i]));
    for (int i = 0; i < S.nhidden; i++) cJSON_AddItemToArray(hid, cJSON_CreateString(S.hidden[i]));
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/layout", body, 0);
    free(body);
    cJSON_Delete(o);
}

void parse_layout(const char *json)
{
    cJSON *o = cJSON_Parse(json);
    if (!o) return;
    cJSON *v;
    S.norder = S.nhidden = 0;
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(o, "order"))
        if (cJSON_IsString(v) && S.norder < MAX_APPS) snprintf(S.order[S.norder++], ID_LEN, "%s", v->valuestring);
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(o, "hidden"))
        if (cJSON_IsString(v) && S.nhidden < MAX_APPS) snprintf(S.hidden[S.nhidden++], ID_LEN, "%s", v->valuestring);
    cJSON_Delete(o);
    S.layout_loaded = 1;
    if (S.napps) { /* the apps arrived first (the requests race): put them in this order now */
        rebuild_items();
        S.shelf_cur = S.page_app = S.prev_app = -1;
    }
}

static void free_app(App *a)
{
    tex_free(&a->logo_tex);
    tex_free(&a->cover_tex);
    tex_free(&a->icon_tex);
    tex_free(&a->art_tex);
    tex_free(&a->label);
    tex_free(&a->big);
    tex_free(&a->in_name);
    tex_free(&a->in_dev);
}

/* The app list is asked for with the count of questions about the wallpaper so far: its answer says where the
 * wallpaper is too, and one asked for before the last of those may say where it was. */
void apps_ask(void)
{
    net_get_json("/api/apps", TAG_APPS, 0, S.wall_req);
}

/* 0: no apps in it (not JSON, or none: webOS always has some), an answer as good as none. asked: what its
 * request was sent with (apps_ask). */
int parse_apps(const char *json, int asked)
{
    cJSON *o = cJSON_Parse(json);
    cJSON *arr = cJSON_GetObjectItem(o, "apps"), *v;
    if (!cJSON_GetArraySize(arr)) {
        cJSON_Delete(o);
        return 0;
    }
    /* the wallpaper, known with the list so the first page drawn has it (a service from before it says nothing: none) */
    if (asked == S.wall_req) wall_set(jstr(o, "wallpaper"));

    /* skip the rebuild when nothing changed: keeps textures and focus (64-bit FNV-1a over all IDs: never truncates) */
    Uint64 sig = 1469598103934665603ULL;
    int sig_n = 0;
    cJSON_ArrayForEach(v, arr) {
        if (sig_n >= MAX_APPS) break;
        for (const unsigned char *p = (const unsigned char *)jstr(v, "id"); *p; p++)
            sig = (sig ^ *p) * 1099511628211ULL;
        if (cJSON_IsTrue(cJSON_GetObjectItem(v, "input"))) /* (an input's capsule: its name, in the language in use, and what's plugged in) */
            for (int f = 0; f < 2; f++)
                for (const unsigned char *p = (const unsigned char *)jstr(v, f ? "device" : "title"); *p; p++)
                    sig = (sig ^ (*p + f)) * 1099511628211ULL;
        sig = (sig ^ 255u) * 1099511628211ULL;
        sig_n++;
    }
    if (S.napps && sig_n == S.apps_sig_n && sig == S.apps_sig) {
        cJSON_ArrayForEach(v, arr) { /* (the input in front last: its green dot, in place) */
            App *a = cJSON_IsTrue(cJSON_GetObjectItem(v, "input")) ? app_by_id(jstr(v, "id")) : NULL;
            if (a) a->active = cJSON_IsTrue(cJSON_GetObjectItem(v, "active"));
        }
        cJSON_Delete(o);
        return 1;
    }
    S.apps_sig = sig;
    S.apps_sig_n = sig_n;

    char keep[ID_LEN] = "";
    App *fa = item_app(S.focus);
    if (fa) snprintf(keep, sizeof keep, "%s", fa->id);

    /* the Top Shelf's picture stays until one from the new list covers it */
    for (int l = 0; l < 2; l++) {
        Pic *p = l ? &S.pic_top : &S.pic_under;
        if (p->kind == PIC_ART) pic_hold(p, p->i >= 0 && p->i < S.napps ? &S.apps[p->i].art_tex : NULL);
        else if (p->kind == PIC_GLOW || p->kind == PIC_COVER) pic_hold(p, p->i >= 0 && p->i < S.napps ? &S.apps[p->i].cover_tex : NULL);
    }
    S.page_app = S.prev_app = -1;
    for (int i = 0; i < S.napps; i++) free_app(&S.apps[i]);
    memset(S.apps, 0, sizeof S.apps);
    S.napps = 0;
    net_drop(TAG_ICON, -1, S.generation); /* the old list's pictures, waiting or on their way: their apps are gone */
    net_drop(TAG_ART, -1, S.generation);
    S.generation++;
    cJSON_ArrayForEach(v, arr) {
        if (S.napps >= MAX_APPS) break;
        App *a = &S.apps[S.napps++];
        snprintf(a->id, sizeof a->id, "%s", jstr(v, "id"));
        text_fmt(a->title, sizeof a->title, "%s", jstr(v, "title"));
        snprintf(a->icon, sizeof a->icon, "%s", jstr(v, "icon"));
        snprintf(a->art, sizeof a->art, "%s", jstr(v, "art"));
        a->has_col = parse_hex(jstr(v, "color"), a->col);
        a->removable = cJSON_IsTrue(cJSON_GetObjectItem(v, "removable"));
        a->input = cJSON_IsTrue(cJSON_GetObjectItem(v, "input"));
        a->active = cJSON_IsTrue(cJSON_GetObjectItem(v, "active"));
        a->listed = cJSON_IsTrue(cJSON_GetObjectItem(v, "listed"));
        text_fmt(a->device, sizeof a->device, "%s", jstr(v, "device"));
    }
    cJSON_Delete(o);

    inputs_rebuild();
    rebuild_items();
    for (int i = 0; i < S.nitems; i++) {
        App *a = item_app(i);
        if (a && keep[0] && !strcmp(a->id, keep)) S.focus = i;
    }
    request_icons();
    S.shelf_cur = -1;
    return 1;
}

/* Every app's icon (its tile's logo and cover are made from it): the rows on screen first, then the
 * ones next to them, then the rest; apps you've hidden last. */
void request_icons(void)
{
    int asked[MAX_APPS] = { 0 }, row = S.focus / COLS;
    for (int k = 0; k < S.nitems + S.napps; k++) {
        int i = k < S.nitems ? S.items[k] : k - S.nitems; /* (in their order on screen, then any left: hidden) */
        if (i < 0 || asked[i] || !S.apps[i].icon[0]) continue;
        asked[i] = 1;
        int d = k < S.nitems ? abs(k / COLS - row) : 99;
        S.apps[i].icon_state = 1;
        net_get_image(S.apps[i].icon, TAG_ICON, i, S.generation, 1, ICON_FIT, ICON_FIT, d <= 1 ? PRIO_NOW : d <= 3 ? PRIO_SOON : PRIO_LATER);
    }
}

/* Opens an app. params: where in it (its launch parameters, as JSON), or NULL; hint: an
 * optional message the system shows over the app once it has opened. */
void launch_app(const char *id, const char *params, const char *hint)
{
    cJSON *o = cJSON_CreateObject(), *p = params ? cJSON_Parse(params) : NULL;
    cJSON_AddStringToObject(o, "id", id);
    if (p) cJSON_AddItemToObject(o, "params", p);
    if (hint && hint[0]) cJSON_AddStringToObject(o, "toast", hint);
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/launch", body, TAG_LAUNCH);
    free(body);
    cJSON_Delete(o);
    S.away = 1;
}

void launch(const char *id, const char *hint) { launch_app(id, NULL, hint); }

/* OK on a Continue Watching card whose app can't be told what to play: it opens, and says where the title is */
void open_at_title(const App *a, const char *name)
{
    char hint[300];
    text_fmt(hint, sizeof hint, T(CONTINUE_HINT), name, a->title);
    launch(a->id, hint);
    text_fmt(hint, sizeof hint, T("Opening %s. Look for \xE2\x80\x9C%s\xE2\x80\x9D in Continue Watching."), a->title, name);
    toast(hint, 6000);
}

/* Plays a title in its app (from_start: from its start, else from where it stopped): the service opens the app and
 * has it start the title there, through Jellyfin's server, or Stremio Origin's link (from its start: its receiver,
 * paired; origin.c). A title the service doesn't know gets what OK does on any card (results.c). */
void resume_title(const App *a, const char *id, int from_start)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "app", a->id);
    cJSON_AddStringToObject(o, "source", SRC_ID[media_source(a)]);
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddBoolToObject(o, "fromStart", from_start);
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/resume", body, TAG_RESUME);
    free(body);
    cJSON_Delete(o);
    S.away = 1;
    copy_id(S.resume_app, a->id);
    S.resume_hint[0] = 0;
    for (int i = 0; i < S.nrail; i++)
        if (!strcmp(S.rail[i].id, id)) text_fmt(S.resume_hint, sizeof S.resume_hint, T(CONTINUE_HINT), S.rail[i].name, a->title);
    char msg[200];
    text_fmt(msg, sizeof msg, T("Opening %s\xE2\x80\xA6"), a->title);
    toast(msg, 6000);
}

void launch_recommendation(const char *id, const char *recommendation_id, const char *hint)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "id", id);
    cJSON_AddStringToObject(o, "recommendationId", recommendation_id);
    if (hint && hint[0]) cJSON_AddStringToObject(o, "toast", hint);
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/launch", body, TAG_LAUNCH);
    free(body);
    cJSON_Delete(o);
    S.away = 1;
}

void close_apps(const char *id)
{
    cJSON *o = cJSON_CreateObject();
    if (id) cJSON_AddStringToObject(o, "id", id);
    else cJSON_AddTrueToObject(o, "all");
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/close", body, TAG_CLOSED);
    free(body);
    cJSON_Delete(o);
}

App *app_by_id(const char *id)
{
    for (int i = 0; i < S.napps; i++)
        if (!strcmp(S.apps[i].id, id)) return &S.apps[i];
    return NULL;
}


void open_app_sheet(void)
{
    App *a = item_app(S.focus);
    if (!a || S.zone != 0) return;
    sheet_open(a->title);
    sheet_add(T("Move"), ACT_MOVE, 0, 0);
    sheet_add(T("Move to Front"), ACT_FRONT, 0, 0);
    int src = media_source(a);
    if (src && !(src == SRC_STREMIO ? S.rail_stremio : S.src_connected[src])) {
        char t[96];
        text_fmt(t, sizeof t, T("Sign In to %s"), SRC_NAME[src]);
        sheet_add(t, ACT_MEDIA_LINK, src, 0);
    }
    if (!a->feat_subs) { /* (your YouTube subscriptions aren't its recommendations: Settings -> Accounts signs out) */
        if (is_recs_hidden(a->id)) sheet_add_app(T("Show Recommendations"), ACT_RECS, a->id, 0);
        else if (a->feat_recs) sheet_add_app(T("Hide Recommendations"), ACT_RECS, a->id, 0); /* its own, in its Top Shelf */
    }
    sheet_add(T("Hide App"), ACT_HIDE, 0, 0); /* not red: Hidden gives it back */
    if (a->removable) sheet_add_app(T("Delete App"), ACT_DELETE_ASK, a->id, 1); /* from the TV, like tvOS's */
    sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
}

/* Hold OK on a Jellyfin card, or on a Stremio one with Stremio Origin. Its button keeps the title's id: the carousel
 * can change behind the sheet. */
void open_card_sheet(void)
{
    App *a = item_app(S.focus);
    if (!a || S.rail_index >= S.nrail) return;
    const RailItem *it = &S.rail[S.rail_index];
    char name[ID_LEN], t[ID_LEN + 48];
    sheet_open(it->name);
    if (it->progress > 0) sheet_add_app(T("Play From Beginning"), ACT_PLAY_START, it->id, 0); /* (a next episode starts there anyway) */
    short_title(a, name, sizeof name);
    text_fmt(t, sizeof t, T("Open %s"), name);
    sheet_add_app(t, ACT_LAUNCH_ID, a->id, 0);
    sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
}

void open_hidden_sheet(void)
{
    sheet_open(T("Hidden Apps"));
    int n = 0;
    for (int i = 0; i < S.napps; i++) {
        if (!is_hidden(S.apps[i].id)) continue;
        char label[200];
        text_fmt(label, sizeof label, T("Show \xE2\x80\x9C%s\xE2\x80\x9D"), S.apps[i].title);
        sheet_add_app(label, ACT_UNHIDE, S.apps[i].id, 0);
        n++;
    }
    if (n > 1) sheet_add(T("Show All"), ACT_UNHIDE_ALL, 0, 0);
    sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
}

void move_item_to(int to)
{
    int last = S.nitems - 1;
    if (last >= 0 && S.items[last] < 0) last--; /* never past the Hidden tile */
    if (to > last) to = last;
    if (to < 0 || to == S.focus) return;
    int v = S.items[S.focus];
    if (to < S.focus) memmove(&S.items[to + 1], &S.items[to], (S.focus - to) * sizeof(int));
    else memmove(&S.items[S.focus], &S.items[S.focus + 1], (to - S.focus) * sizeof(int));
    S.items[to] = v;
    S.focus = to;
}

/* the app list hasn't come yet (and Home+ isn't stuck on an error) */
int apps_loading(void) { return !S.nitems && (S.setup <= SETUP_RESTARTING || S.setup == SETUP_DONE); }

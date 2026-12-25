/* Home+ native: the apps: the list from the service, your layout (order, hidden), launching and closing them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

/* ------------------------------------------------------------------ items & layout */

/* an input that's in the inputs' row, not the grid: one webOS doesn't list as an app (Live TV) is in neither while the
 * row is off */
int in_row(const App *a) { return a->input && (!S.inputs_off || !a->listed); }

void rebuild_items(void)
{
    int used[MAX_APPS] = { 0 };
    int shown[MAX_FOLDERS] = { 0 };
    folder_cache();
    S.nitems = 0;
    for (int o = 0; o < S.norder; o++) {
        if (!strncmp(S.order[o], "folder:", 7)) {
            for (int f = 0; f < MAX_FOLDERS; f++) {
                if (!shown[f] && S.folders[f].nvisible && !strcmp(S.folders[f].id, S.order[o])) {
                    S.items[S.nitems++] = folder_value(f);
                    shown[f] = 1;
                    break;
                }
            }
            continue;
        }
        for (int i = 0; i < S.napps; i++) {
            if (!used[i] && !in_row(&S.apps[i]) && !strcmp(S.apps[i].id, S.order[o])) {
                used[i] = 1;
                if (!S.folder_for_app[i] && !is_hidden(S.apps[i].id) && !S.apps[i].deleted) S.items[S.nitems++] = i;
                break;
            }
        }
    }
    for (int i = 0; i < S.napps; i++)
        if (!used[i] && !in_row(&S.apps[i]) && !S.folder_for_app[i] && !is_hidden(S.apps[i].id) && !S.apps[i].deleted) S.items[S.nitems++] = i;
    for (int f = 0; f < MAX_FOLDERS; f++)
        if (!shown[f] && S.folders[f].nvisible) S.items[S.nitems++] = folder_value(f);
    int any_hidden = 0;
    for (int i = 0; i < S.napps; i++) if (is_hidden(S.apps[i].id)) any_hidden = 1;
    if (any_hidden) S.items[S.nitems++] = ITEM_HIDDEN;
    if (S.focus >= S.nitems) S.focus = S.nitems > 0 ? S.nitems - 1 : 0;
}

/* rebuild_items, the focus kept on the same app (the inputs' row turned on or off adds or takes tiles before it) */
void rebuild_items_keep(void)
{
    char keep[ID_LEN] = "";
    App *fa = item_app(S.focus);
    if (fa) copy_id(keep, fa->id);
    else if (folder_at(S.focus)) copy_id(keep, folder_at(S.focus)->id);
    rebuild_items();
    for (int i = 0; keep[0] && i < S.nitems; i++) {
        App *a = item_app(i);
        Folder *f = folder_at(i);
        if ((a && !strcmp(a->id, keep)) || (f && !strcmp(f->id, keep))) S.focus = i;
    }
}

static int app_index(const char *id)
{
    for (int i = 0; i < S.napps; i++) if (!strcmp(S.apps[i].id, id)) return i;
    return -1;
}

void save_layout(void)
{
    /* order = what's on screen, then hidden apps (their position doesn't matter). An HDMI input in the inputs' row
     * isn't on screen but keeps its place: after the app it followed before */
    static char old[MAX_ORDER][ID_LEN];
    int nold = S.norder;
    for (int i = 0; i < nold; i++) copy_id(old[i], S.order[i]);
    S.norder = 0;
    for (int i = 0; i < S.nitems && S.norder < MAX_ORDER; i++) {
        App *a = item_app(i);
        Folder *f = folder_at(i);
        if (a) copy_id(S.order[S.norder++], a->id);
        else if (f) copy_id(S.order[S.norder++], f->id);
    }
    for (int k = 0; k < nold && S.norder < MAX_ORDER; k++) {
        int a = app_index(old[k]);
        if (a < 0 || S.folder_for_app[a] || !S.apps[a].input || !S.apps[a].listed || !in_row(&S.apps[a]) || is_hidden(old[k])) continue;
        int at = 0; /* after the nearest app before it that's still in the order */
        for (int p = k - 1; p >= 0 && !at; p--)
            for (int j = 0; j < S.norder; j++) if (!strcmp(S.order[j], old[p])) { at = j + 1; break; }
        memmove(S.order[at + 1], S.order[at], (size_t)(S.norder - at) * ID_LEN);
        copy_id(S.order[at], old[k]);
        S.norder++;
    }
    for (int i = 0; i < S.napps && S.norder < MAX_ORDER; i++) if (is_hidden(S.apps[i].id)) copy_id(S.order[S.norder++], S.apps[i].id);

    cJSON *o = cJSON_CreateObject(), *ord = cJSON_AddArrayToObject(o, "order"), *hid = cJSON_AddArrayToObject(o, "hidden");
    for (int i = 0; i < S.norder; i++) cJSON_AddItemToArray(ord, cJSON_CreateString(S.order[i]));
    for (int i = 0; i < S.nhidden; i++) cJSON_AddItemToArray(hid, cJSON_CreateString(S.hidden[i]));
    folder_write(o);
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
        if (cJSON_IsString(v) && S.norder < MAX_ORDER) snprintf(S.order[S.norder++], ID_LEN, "%s", v->valuestring);
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(o, "hidden"))
        if (cJSON_IsString(v) && S.nhidden < MAX_APPS) snprintf(S.hidden[S.nhidden++], ID_LEN, "%s", v->valuestring);
    folder_parse(o);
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

/* one entry of the list into a (cleared) app */
static void read_app(App *a, cJSON *v)
{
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

static int is_input(cJSON *v) { return cJSON_IsTrue(cJSON_GetObjectItem(v, "input")); }
static int is_listed(cJSON *v) { return !is_input(v) || cJSON_IsTrue(cJSON_GetObjectItem(v, "listed")); }

/* The apps of an answer in webOS's order, an HDMI input it lists as an app among them ("place"), plugged in (an
 * input, which the service lists first) or not (an app like any other): either way it's in the same place here. */
static int listed_apps(cJSON *arr, cJSON **seq)
{
    cJSON *v;
    int n = 0;
    cJSON_ArrayForEach(v, arr) if (!is_input(v) && n < MAX_APPS) seq[n++] = v;
    for (int last = -1;;) { /* from the first place on, so each lands in its own */
        cJSON *next = NULL;
        int at = MAX_APPS;
        cJSON_ArrayForEach(v, arr) {
            cJSON *p = cJSON_GetObjectItem(v, "place");
            if (is_input(v) && is_listed(v) && cJSON_IsNumber(p) && p->valueint > last && p->valueint < at) { next = v; at = p->valueint; }
        }
        if (!next || n >= MAX_APPS) return n;
        last = at;
        if (at > n) at = n;
        memmove(&seq[at + 1], &seq[at], (size_t)(n - at) * sizeof *seq);
        seq[at] = next;
        n++;
    }
}

/* the inputs' places in their row: the order they're listed in */
static void number_inputs(cJSON *arr)
{
    cJSON *v;
    int row = 0;
    cJSON_ArrayForEach(v, arr) {
        if (!is_input(v)) continue;
        row++;
        for (int i = 0; i < S.napps; i++) if (S.apps[i].input && !strcmp(S.apps[i].id, jstr(v, "id"))) S.apps[i].row = row;
    }
}

/* an app that's still in the list: what the new answer says of it, its pictures kept. 1: something to draw changed */
static int update_app(App *a, cJSON *v)
{
    App now;
    memset(&now, 0, sizeof now);
    read_app(&now, v);
    int named = strcmp(a->title, now.title) || strcmp(a->device, now.device), moved = a->input != now.input || a->listed != now.listed;
    a->active = now.active;
    a->input = now.input;
    a->listed = now.listed;
    a->removable = now.removable;
    if (named) { /* its name is drawn again */
        memcpy(a->title, now.title, sizeof a->title);
        memcpy(a->device, now.device, sizeof a->device);
        tex_free(&a->label);
        tex_free(&a->big);
        tex_free(&a->in_name);
        tex_free(&a->in_dev);
    }
    return named || moved;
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

    /* The apps webOS lists go first in S.apps, and the inputs it doesn't (Live TV, a player behind a receiver) after
     * them. While the first are the same, all of it changes in place and every app keeps its pictures: a device turned
     * on or off, its CEC name, an HDMI input going from the grid to the row, a name in another language. Else the lot
     * is made again. 64-bit FNV-1a over their ids: never truncates. */
    cJSON *seq[MAX_APPS];
    int sig_n = listed_apps(arr, seq);
    Uint64 sig = 1469598103934665603ULL;
    for (int i = 0; i < sig_n; i++) {
        for (const unsigned char *p = (const unsigned char *)jstr(seq[i], "id"); *p; p++)
            sig = (sig ^ *p) * 1099511628211ULL;
        sig = (sig ^ 255u) * 1099511628211ULL;
    }
    if (S.napps && sig_n == S.apps_sig_n && sig == S.apps_sig) {
        char focus_in[ID_LEN] = "";
        if (S.zone == ZONE_INPUTS && S.input_index < S.ninputs) copy_id(focus_in, S.apps[S.inputs[S.input_index]].id);
        int changed = 0, k = sig_n;
        for (int i = 0; i < sig_n; i++) changed |= update_app(&S.apps[i], seq[i]);
        int same = 1; /* the same inputs after them */
        cJSON_ArrayForEach(v, arr) {
            if (is_listed(v)) continue;
            if (k >= S.napps || strcmp(S.apps[k].id, jstr(v, "id"))) same = 0;
            k++;
        }
        if (same && k == S.napps) {
            k = sig_n;
            cJSON_ArrayForEach(v, arr) if (!is_listed(v)) changed |= update_app(&S.apps[k++], v);
        } else {
            changed = 1;
            for (int i = sig_n; i < S.napps; i++) free_app(&S.apps[i]);
            memset(&S.apps[sig_n], 0, (size_t)(MAX_APPS - sig_n) * sizeof S.apps[0]);
            S.napps = sig_n;
            cJSON_ArrayForEach(v, arr) if (!is_listed(v) && S.napps < MAX_APPS) read_app(&S.apps[S.napps++], v);
        }
        if (changed) {
            number_inputs(arr);
            inputs_rebuild();
            for (int i = 0; focus_in[0] && i < S.ninputs; i++) /* the focus stays on its capsule, if it's still there */
                if (!strcmp(S.apps[S.inputs[i]].id, focus_in)) S.input_index = i;
            input_show(S.input_index);
            rebuild_items_keep();
        }
        cJSON_Delete(o);
        return 1;
    }
    S.apps_sig = sig;
    S.apps_sig_n = sig_n;

    char keep[ID_LEN] = "";
    App *fa = item_app(S.focus);
    Folder *ff = folder_at(S.focus);
    if (fa) snprintf(keep, sizeof keep, "%s", fa->id);
    else if (ff) copy_id(keep, ff->id);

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
    for (int i = 0; i < sig_n; i++) read_app(&S.apps[S.napps++], seq[i]);
    cJSON_ArrayForEach(v, arr) if (!is_listed(v) && S.napps < MAX_APPS) read_app(&S.apps[S.napps++], v);
    number_inputs(arr);
    cJSON_Delete(o);

    inputs_rebuild();
    rebuild_items();
    for (int i = 0; i < S.nitems; i++) {
        App *a = item_app(i);
        Folder *f = folder_at(i);
        if (keep[0] && ((a && !strcmp(a->id, keep)) || (f && !strcmp(f->id, keep)))) S.focus = i;
    }
    request_icons();
    S.shelf_cur = -1;
    return 1;
}

static void request_icon(int i, int d, int *asked)
{
    if (i < 0 || asked[i] || !S.apps[i].icon[0]) return;
    asked[i] = 1;
    S.apps[i].icon_state = 1;
    net_get_image(S.apps[i].icon, TAG_ICON, i, S.generation, 1, ICON_FIT, ICON_FIT, d <= 1 ? PRIO_NOW : d <= 3 ? PRIO_SOON : PRIO_LATER);
}

/* Every app's icon (its tile's logo and cover are made from it): the rows on screen first, then the
 * ones next to them, then the rest; apps you've hidden last. */
void request_icons(void)
{
    int asked[MAX_APPS] = { 0 }, row = S.focus / COLS;
    for (int k = 0; k < S.nitems; k++) {
        Folder *f = folder_at(k);
        int d = abs(k / COLS - row);
        if (f) {
            for (int i = 0; i < f->nvisible; i++) request_icon(f->visible[i], d, asked);
        } else request_icon(S.items[k], d, asked);
    }
    for (int i = 0; i < S.napps; i++) request_icon(i, 99, asked);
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
    if (S.zone != ZONE_GRID) return;
    Folder *f = folder_at(S.focus);
    if (f) { folder_options(f); return; }
    App *a = item_app(S.focus);
    if (!a) return;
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
    if (folder_can_create()) sheet_add(T("Create Folder"), ACT_FOLDER_PICK, FOLDER_CREATE, 0);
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
    if (last >= 0 && S.items[last] == ITEM_HIDDEN) last--; /* never past the Hidden tile */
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

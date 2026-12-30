/* Home+ native: the apps: the list from the service, your layout (order, hidden), launching and closing them. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

/* ------------------------------------------------------------------ items & layout */

/* A port can have both a capsule and a tile. Otherwise keep webOS's own tiles while the row is off. */
static int in_grid(const App *a) { return a->hdmi_grid || !a->input || (S.inputs_off && a->listed); }

static int input_id(const char *id)
{
    if (!strcmp(id, "com.webos.app.livetv")) return 1;
    if (strncmp(id, "com.webos.app.hdmi", 18)) return 0;
    const char *port = id + 18, *end = port + strspn(port, "0123456789");
    return end != port && (!*end || *end == '#'); /* a port or its downstream CEC device */
}

void rebuild_items(void)
{
    int used[MAX_APPS] = { 0 };
    S.nitems = 0;
    for (int o = 0; o < S.norder; o++) {
        for (int i = 0; i < S.napps; i++) {
            if (!used[i] && in_grid(&S.apps[i]) && !strcmp(S.apps[i].id, S.order[o])) {
                used[i] = 1;
                if (!is_hidden(S.apps[i].id) && !S.apps[i].deleted) S.items[S.nitems++] = i;
            }
        }
    }
    for (int i = 0; i < S.napps; i++) if (!used[i] && in_grid(&S.apps[i]) && !is_hidden(S.apps[i].id) && !S.apps[i].deleted) S.items[S.nitems++] = i;
    int any_hidden = 0;
    for (int i = 0; i < S.napps; i++) if (is_hidden(S.apps[i].id)) any_hidden = 1;
    if (any_hidden) S.items[S.nitems++] = -1;
    if (S.focus >= S.nitems) S.focus = S.nitems > 0 ? S.nitems - 1 : 0;
}

/* rebuild_items, the focus kept on the same app (the inputs' row turned on or off adds or takes tiles before it) */
void rebuild_items_keep(void)
{
    char keep[ID_LEN] = "";
    App *fa = item_app(S.focus);
    if (fa) copy_id(keep, fa->id);
    rebuild_items();
    for (int i = 0; keep[0] && i < S.nitems; i++)
        if (S.items[i] >= 0 && !strcmp(S.apps[S.items[i]].id, keep)) S.focus = i;
}

static int order_index(const char *id)
{
    for (int i = 0; i < S.norder; i++) if (!strcmp(S.order[i], id)) return i;
    return -1;
}

/* Whether the apps' order can be changed: only once the saved one is in, as saving replaces it (and what's hidden) whole.
 * Until then it says so, and asks for it again at once. */
int layout_ready(void)
{
    if (S.layout_loaded) return 1;
    S.next_retry = SDL_GetTicks() | 1;
    toast(T("Starting the Home+ service\xE2\x80\xA6"), 3000);
    return 0;
}

void save_layout(void)
{
    if (!S.layout_loaded) return;
    /* Keep inputs missing from the grid (disconnected or Off) after the app they followed. */
    static char old[MAX_APPS][ID_LEN];
    int nold = S.norder;
    for (int i = 0; i < nold; i++) copy_id(old[i], S.order[i]);
    S.norder = 0;
    for (int i = 0; i < S.nitems && S.norder < MAX_APPS; i++) if (S.items[i] >= 0) copy_id(S.order[S.norder++], S.apps[S.items[i]].id);
    for (int k = 0; k < nold && S.norder < MAX_APPS; k++) {
        if (!input_id(old[k]) || order_index(old[k]) >= 0) continue;
        int at = 0; /* after the nearest app before it that's still in the order */
        for (int p = k - 1; p >= 0 && !at; p--) at = order_index(old[p]) + 1;
        if (at < S.norder) memmove(S.order[at + 1], S.order[at], (size_t)(S.norder - at) * ID_LEN);
        copy_id(S.order[at], old[k]);
        S.norder++;
    }
    for (int i = 0; i < S.napps && S.norder < MAX_APPS; i++)
        if (is_hidden(S.apps[i].id) && order_index(S.apps[i].id) < 0) copy_id(S.order[S.norder++], S.apps[i].id);

    cJSON *o = cJSON_CreateObject(), *ord = cJSON_AddArrayToObject(o, "order"), *hid = cJSON_AddArrayToObject(o, "hidden");
    for (int i = 0; i < S.norder; i++) cJSON_AddItemToArray(ord, cJSON_CreateString(S.order[i]));
    for (int i = 0; i < S.nhidden; i++) cJSON_AddItemToArray(hid, cJSON_CreateString(S.hidden[i]));
    char *body = cJSON_PrintUnformatted(o);
    net_post("/api/layout", body, 0);
    free(body);
    cJSON_Delete(o);
}

static int by_name(const void *a, const void *b)
{
    int i = *(const int *)a, k = *(const int *)b, d = name_cmp(S.apps[i].title, S.apps[k].title);
    return d ? d : i - k; /* the same name: webOS's order */
}

/* The order becomes the apps' names', saved as one made with Move is. An HDMI input in the inputs' row is sorted with
 * them, so its tile is in its place once the row is off. */
void sort_apps(void)
{
    if (!layout_ready()) return;
    int all[MAX_APPS], n = 0;
    for (int i = 0; i < S.napps; i++) if (!S.apps[i].input || S.apps[i].listed || S.apps[i].hdmi_grid) all[n++] = i;
    qsort(all, (size_t)n, sizeof *all, by_name);
    for (int i = 0; i < n; i++) copy_id(S.order[i], S.apps[all[i]].id);
    S.norder = n;
    rebuild_items_keep();
    save_layout();
}

void parse_layout(const char *json)
{
    cJSON *o = cJSON_Parse(json);
    if (!cJSON_IsObject(o)) {
        cJSON_Delete(o);
        return;
    }
    cJSON *v;
    S.norder = S.nhidden = 0;
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(o, "order"))
        if (cJSON_IsString(v) && S.norder < MAX_APPS) snprintf(S.order[S.norder++], ID_LEN, "%s", v->valuestring);
    cJSON_ArrayForEach(v, cJSON_GetObjectItem(o, "hidden"))
        if (cJSON_IsString(v) && S.nhidden < MAX_APPS) snprintf(S.hidden[S.nhidden++], ID_LEN, "%s", v->valuestring);
    cJSON_Delete(o);
    S.layout_loaded = 1;
    S.layout_tries = 0;
    if (S.napps) { /* the apps arrived first (the requests race): put them in this order now */
        inputs_rebuild();
        App *fa = S.people.turn ? item_app(S.focus) : NULL; /* someone else's: the Top Shelf stays on the app it's on, if that's in their first row */
        if (fa) {
            char at[ID_LEN];
            copy_id(at, fa->id);
            rebuild_items_keep();
            fa = item_app(S.focus);
            if (!fa || strcmp(fa->id, at) || S.focus >= COLS) S.focus = 0;
        } else {
            rebuild_items();
        }
        S.shelf_cur = S.page_app = S.prev_app = -1;
    }
}

static void free_app(App *a)
{
    if (a->icon_state == 1) net_drop(TAG_ICON, (int)(a - S.apps), a->icon_gen);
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
    a->hdmi_grid = cJSON_IsTrue(cJSON_GetObjectItem(v, "hdmiGrid"));
    a->active = cJSON_IsTrue(cJSON_GetObjectItem(v, "active"));
    a->listed = cJSON_IsTrue(cJSON_GetObjectItem(v, "listed"));
    text_fmt(a->device, sizeof a->device, "%s", jstr(v, "device"));
}

static int is_input(cJSON *v)
{
    return cJSON_IsTrue(cJSON_GetObjectItem(v, "input")) || cJSON_IsTrue(cJSON_GetObjectItem(v, "hdmiGrid"));
}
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
        if (!cJSON_IsTrue(cJSON_GetObjectItem(v, "input"))) continue;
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
    moved |= a->hdmi_grid != now.hdmi_grid;
    a->hdmi_grid = now.hdmi_grid;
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

static void request_icons_from(int first, int only_idle);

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
    if (asked == S.wall_req) {
        wall_set(jstr(o, "wallpaper"));
        wall_album(cJSON_GetObjectItem(o, "wallpaperAlbum"));
    }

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
        int replaced = 0;
        cJSON_ArrayForEach(v, arr) {
            if (is_listed(v) || k >= MAX_APPS) continue;
            App *a = &S.apps[k];
            if (k < S.napps && !strcmp(a->id, jstr(v, "id"))) changed |= update_app(a, v);
            else {
                if (k < S.napps) free_app(a);
                memset(a, 0, sizeof *a);
                read_app(a, v);
                replaced = 1;
            }
            k++;
        }
        for (int i = k; i < S.napps; i++) free_app(&S.apps[i]);
        changed |= replaced || k != S.napps;
        S.napps = k;
        if (changed) {
            number_inputs(arr);
            inputs_rebuild();
            for (int i = 0; focus_in[0] && i < S.ninputs; i++) /* the focus stays on its capsule, if it's still there */
                if (!strcmp(S.apps[S.inputs[i]].id, focus_in)) S.input_index = i;
            input_show(S.input_index);
            rebuild_items_keep();
            if (replaced) request_icons_from(sig_n, 1);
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
    net_drop(TAG_ART, -1, S.generation); /* the old list's artwork: its apps are gone */
    S.generation++;
    for (int i = 0; i < sig_n; i++) read_app(&S.apps[S.napps++], seq[i]);
    cJSON_ArrayForEach(v, arr) if (!is_listed(v) && S.napps < MAX_APPS) read_app(&S.apps[S.napps++], v);
    number_inputs(arr);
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
static void request_icons_from(int first, int only_idle)
{
    int asked[MAX_APPS] = { 0 }, row = S.focus / COLS;
    for (int k = 0; k < S.nitems + S.napps; k++) {
        int i = k < S.nitems ? S.items[k] : k - S.nitems; /* (in their order on screen, then any left: hidden) */
        if (i < first || asked[i] || !S.apps[i].icon[0] || (only_idle && S.apps[i].icon_state)) continue;
        asked[i] = 1;
        int d = k < S.nitems ? abs(k / COLS - row) : 99;
        App *a = &S.apps[i];
        if (a->icon_state == 1) net_drop(TAG_ICON, i, a->icon_gen);
        a->icon_state = 1;
        a->icon_gen = ++S.icon_gen;
        net_get_image(a->icon, TAG_ICON, i, a->icon_gen, 1, ICON_FIT, ICON_FIT, d <= 1 ? PRIO_NOW : d <= 3 ? PRIO_SOON : PRIO_LATER);
    }
}

void request_icons(void) { request_icons_from(0, 0); }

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
    sheet_add(T("Sort by Name"), ACT_SORT, 0, 0); /* every app, not this one alone: it asks first */
    int src = media_source(a);
    if (src && S.accounts_known && !(src == SRC_STREMIO ? S.rail_stremio : S.src_connected[src])) {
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

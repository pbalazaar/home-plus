/* Home+ native: the wallpaper, a picture of the owner's own that the Top Shelf shows behind an app with no artwork,
 * where its glow was. It's sent from a phone, through the page the keys use; the service keeps it
 * (service/wallpaper.js) and says where it is, at an address for each picture: another picture, another address. */
#include <stdio.h>
#include <string.h>

#include "home.h"

/* App a's page shows the wallpaper: there is one (and it could be had), and a has no artwork of its own (or that
 * couldn't be had). An app whose artwork is still on its way keeps its glow until it's in. */
int wall_for(const App *a)
{
    return a && S.wall_path[0] && S.wall_state != 3 && (!a->art[0] || a->art_state == 3);
}

/* Where the service says the wallpaper is ("": there's none). At another address it's another picture: the
 * texture of the one before goes, a layer that shows it keeping it until the next picture covers it, and so does
 * a request for it on its way. Apps ask again about their Top Shelf, since Trending Now comes and goes with a
 * wallpaper (the service decides which an app with no artwork gets). */
void wall_set(const char *path)
{
    if (!path || strlen(path) >= sizeof S.wall_path) path = "";
    if (!strcmp(path, S.wall_path)) return;
    int top = S.pic_top.kind == PIC_WALL, under = S.pic_under.kind == PIC_WALL;
    if (top) pic_hold(&S.pic_top, &S.wall_tex);
    if (top && under) S.pic_under = (Pic){ PIC_NONE, 0 }, S.pic_a = 1; /* (one was fading in over the other) */
    else if (under) pic_hold(&S.pic_under, &S.wall_tex);
    tex_free(&S.wall_tex);
    if (S.wall_state == 1) net_drop(TAG_WALL, 0, S.wall_gen);
    S.wall_gen++;
    snprintf(S.wall_path, sizeof S.wall_path, "%s", path);
    S.wall_state = 0;
    for (int i = 0; i < S.napps; i++)
        if (S.apps[i].feat) S.apps[i].feat_refresh = 1;
}

/* The service said the wallpaper changed (the "wallpaper" event): where is it now? */
void wall_ask(void)
{
    net_get_json("/api/wallpaper", TAG_WALLPAPER, 0, ++S.wall_req);
}

/* A page wants the wallpaper (shelf_load): its picture is asked for, once. */
void wall_load(void)
{
    if (!S.wall_path[0] || S.wall_state) return;
    S.wall_state = 1;
    net_get_image(S.wall_path, TAG_WALL, 0, S.wall_gen, 0, W, H, PRIO_NOW);
}

/* Another app is in front: the wallpaper's texture goes with the other big pictures (~8 MB on this GPU), unless
 * it's on show or the page Home+ comes back to shows it (keep); a page that wants it loads it again. One that
 * couldn't be had is tried again then. */
void wall_release(int keep)
{
    if (S.wall_state == 3) S.wall_state = 0;
    if (keep || S.pic_under.kind == PIC_WALL || S.pic_top.kind == PIC_WALL) return;
    if (S.wall_state == 1 && net_drop(TAG_WALL, 0, S.wall_gen)) S.wall_state = 0;
    if (S.wall_tex) tex_free(&S.wall_tex), S.wall_state = 0;
}

/* The wallpaper's picture is in, or couldn't be had (1: the screen may change). One asked for at the address
 * before isn't this wallpaper's. */
int wall_picture(Result *r)
{
    if (r->generation != S.wall_gen) return 0;
    tex_free(&S.wall_tex);
    S.wall_tex = r->rgba ? r_tex(r->rgba, r->w, r->h) : NULL;
    S.wall_state = S.wall_tex ? 2 : 3;
    return 1;
}

/* Settings' Display & OLED, if it's on show, says how things are now: its rows, or the page beside the list */
static void wall_rows(void)
{
    if (!S.sheet.open || !S.sheet.split) return;
    if (S.sheet.page != PAGE_DISPLAY && !(S.sheet.page == PAGE_MAIN && S.sheet.cat_page[S.sheet.cat] == PAGE_DISPLAY)) return;
    int parent_index = S.sheet.parent_index;
    settings_page(S.sheet.page, S.sheet.page == PAGE_MAIN ? S.sheet.cat : S.sheet.index);
    S.sheet.parent_index = parent_index;
}

/* The service's answer about the wallpaper, to wall_ask() or to Remove Wallpaper. One to an older question than the
 * last is dropped: it says how things were before. With the phone's page on show for a picture and a picture in,
 * that's the one sent: the sheet closes on its row, which says so. */
void on_wallpaper(Result *r)
{
    if (r->generation != S.wall_req) return;
    cJSON *o = r->status == 200 && r->body ? cJSON_Parse(r->body) : NULL;
    if (!o) {
        if (r->kind == JOB_POST) { /* Remove Wallpaper didn't reach the service: the row says what's true again */
            toast(T("Couldn\xE2\x80\x99t remove the wallpaper"), 3500);
            wall_ask();
        }
        return;
    }
    char was[sizeof S.wall_path];
    snprintf(was, sizeof was, "%s", S.wall_path);
    wall_set(cJSON_IsTrue(cJSON_GetObjectItem(o, "set")) ? jstr(o, "path") : "");
    cJSON_Delete(o);
    if (S.sheet.open && S.sheet.page == PAGE_KEYS && S.keys_for == KEYS_WALLPAPER && S.wall_path[0] && r->kind != JOB_POST) {
        S.keys_for = SRC_NONE;
        if (S.sheet.parent) settings_page(S.sheet.parent, S.sheet.parent_index);
        else sheet_dismiss();
        toast(T("Wallpaper saved"), 3000);
    } else if (strcmp(was, S.wall_path)) {
        wall_rows();
    }
}

/* Settings' Wallpaper row (arg 0): with none, the phone's page for a picture; with one, what to do with it. From
 * that sheet: another picture (1), or none (2: it isn't asked about first, the picture is still on the phone it
 * came from). Apps Without Artwork is its own action (ACT_ARTLESS, actions.c). */
void wall_action(int arg)
{
    int row = S.at_page == PAGE_CONFIRM ? S.at_parent_index : S.at_index; /* the Wallpaper row, to go back to */
    if (arg == 2) {
        wall_set("");
        net_post_for("/api/wallpaper", "{\"remove\":true}", TAG_WALLPAPER, 0, ++S.wall_req);
        settings_page(PAGE_DISPLAY, row);
    } else if (arg == 1 || !S.wall_path[0]) {
        run_action(ACT_KEYS, KEYS_WALLPAPER, NULL);
    } else {
        sheet_open(T("Wallpaper"));
        sheet_body(T("Your own picture, behind apps that have no artwork."));
        sheet_add(T("Choose Another Picture"), ACT_WALLPAPER, 1, 0);
        sheet_add(T("Remove Wallpaper"), ACT_WALLPAPER, 2, 1);
        sheet_add(T("Cancel"), ACT_UP, 0, 0);
        S.sheet.page = PAGE_CONFIRM;
        S.sheet.parent = PAGE_DISPLAY;
        S.sheet.parent_index = row;
    }
}

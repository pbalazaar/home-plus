/* Home+ native: the wallpaper, a picture of the owner's own that the Top Shelf shows behind an app with no artwork,
 * where its glow was, and that's behind the apps below the first row, where the Top Shelf's picture was, blurred.
 * It's sent from a phone, through the page the keys use; the service keeps it (service/src/wallpaper.c) and says where
 * it is, at an address for each picture: another picture, another address. Or the phone sends an Immich album's share
 * link, and the service brings one of its photos after another (service/src/immich.c). */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "home.h"

/* App a's page shows the wallpaper: there is one (and it could be had), and a has no artwork of its own (or that
 * couldn't be had). An app whose artwork is still on its way keeps its glow until it's in. */
int wall_for(const App *a)
{
    return a && S.wall_path[0] && S.wall_state != 3 && (!a->art[0] || a->art_state == 3);
}

/* The apps below the first row are on show, and there's a wallpaper to put behind them (one that could be had).
 * Not with High Contrast: its rows stay on their plain dark background. */
static int grid_wall_wanted(void)
{
    return S.focus >= COLS && !S.high_contrast && S.wall_path[0] && S.wall_state != 3;
}

/* The wallpaper is wanted: by a page of the Top Shelf's, or behind the apps below the first row. So it's loaded
 * (shelf_load), and kept while another app is in front (idle.c). */
int wall_wanted(void)
{
    return grid_wall_wanted() || shelf_wants_wall();
}

/* Where the service says the wallpaper is ("": there's none). At another address it's another picture: the
 * texture of the one before goes, a layer that shows it keeping it until the next picture covers it, and so does
 * a request for it on its way. Behind the apps below the first row it's kept too (grid_old), and there the
 * Top Shelf's layers give way: the grid's covers them, and one texture has one owner. With the first wallpaper, or
 * none any more, apps ask again about their Top Shelf: Trending Now comes and goes with one (the service decides which
 * an app with no artwork gets). */
void wall_set(const char *path)
{
    if (!path || strlen(path) >= sizeof S.wall_path) path = "";
    if (!strcmp(path, S.wall_path)) return;
    int top = S.pic_top.kind == PIC_WALL, under = S.pic_under.kind == PIC_WALL;
    if (S.wall_tex && S.grid_wall >= 0.5f) {
        tex_free(&S.grid_old);
        S.grid_old = S.wall_tex, S.grid_old_a = S.grid_wall;
        S.wall_tex = NULL;
        if (top) S.pic_top = (Pic){ PIC_NONE, 0 };
        if (under) S.pic_under = (Pic){ PIC_NONE, 0 }, S.pic_a = 1;
    } else {
        if (top) pic_hold(&S.pic_top, &S.wall_tex);
        if (top && under) S.pic_under = (Pic){ PIC_NONE, 0 }, S.pic_a = 1; /* (one was fading in over the other) */
        else if (under) pic_hold(&S.pic_under, &S.wall_tex);
    }
    S.grid_wall = 0; /* (the next picture comes in over the one before) */
    tex_free(&S.wall_tex);
    if (S.wall_state == 1) net_drop(TAG_WALL, 0, S.wall_gen);
    S.wall_gen++;
    int first_or_none = !S.wall_path[0] || !path[0];
    snprintf(S.wall_path, sizeof S.wall_path, "%s", path);
    S.wall_state = 0;
    for (int i = 0; first_or_none && i < S.napps; i++)
        if (S.apps[i].feat) S.apps[i].feat_refresh = 1;
}

/* The album the wallpaper is from, as the service names it; not a text: it's from no album */
void wall_album(cJSON *name)
{
    S.wall_from_album = cJSON_IsString(name);
    text_truncate_chars(S.wall_from_album ? name->valuestring : "", S.wall_album, sizeof S.wall_album, 60);
}

/* how often another photo comes from it */
const char *wall_every(void)
{
    return S.wall_minutes == 15 ? T("Every 15 Minutes") : S.wall_minutes == 60 ? T("Every Hour") : T("Every Day");
}

/* The service said the wallpaper changed (the "wallpaper" event): where is it now? */
void wall_ask(void)
{
    net_get_json("/api/wallpaper", TAG_WALLPAPER, 0, ++S.wall_req);
}

/* The wallpaper is wanted (shelf_load): its picture is asked for, once. */
void wall_load(void)
{
    if (!S.wall_path[0] || S.wall_state) return;
    S.wall_state = 1;
    net_get_image(S.wall_path, TAG_WALL, 0, S.wall_gen, 0, W, H, PRIO_NOW);
}

/* Another app is in front: the wallpaper's texture goes with the other big pictures (~8 MB on this GPU), unless
 * it's on show or what Home+ comes back to shows it (keep: a page of the Top Shelf's, or the apps below the first
 * row); what wants it loads it again. One that couldn't be had is tried again then. Back on the first row, nothing
 * of it is left behind the apps; below it, a new picture that's in needs the one before it no more (nobody sees it
 * come in). */
void wall_release(int keep)
{
    if (S.wall_state == 3) S.wall_state = 0;
    int behind = grid_wall_wanted();
    if (!behind || S.wall_tex) {
        tex_free(&S.grid_old);
        S.grid_old_a = 0;
        S.grid_wall = behind ? 1 : 0;
    }
    if (keep || S.pic_under.kind == PIC_WALL || S.pic_top.kind == PIC_WALL) return;
    if (S.wall_state == 1 && net_drop(TAG_WALL, 0, S.wall_gen)) S.wall_state = 0;
    if (S.wall_tex) tex_free(&S.wall_tex), S.wall_state = 0;
}

/* The wallpaper's picture is in, or couldn't be had (1: the screen may change). One asked for at the address
 * before isn't this wallpaper's. While Home+ is hidden (an album's next one) it takes the place of the one before at
 * once, whose texture then goes. */
int wall_picture(Result *r)
{
    if (r->generation != S.wall_gen) return 0;
    tex_free(&S.wall_tex);
    S.wall_tex = r->rgba ? r_tex(r->rgba, r->w, r->h) : NULL;
    S.wall_state = S.wall_tex ? 2 : 3;
    if (S.offscreen && S.wall_tex) {
        shelf_jump();
        wall_release(1);
    }
    return 1;
}

/* Behind the apps below the first row, the wallpaper: it comes in as the grid does (S.scrolled's pace; at once with
 * Reduce Motion) once its picture is in, and goes as the focus returns to the first row, where the Top Shelf has
 * its own picture. The picture before it stays until this one has covered it; with none coming (removed, or it
 * couldn't be had) it goes as the wallpaper does. */
void wall_grid_tick(float dt, int *anim)
{
    int wanted = grid_wall_wanted();
    float in = wanted && S.wall_tex ? 1 : 0, old = wanted ? 1 : 0;
    if (S.reduce_motion) S.grid_wall = in;
    else approach(&S.grid_wall, in, 10, dt, anim);
    if (!S.grid_old) return;
    if (S.reduce_motion) S.grid_old_a = old;
    else approach(&S.grid_old_a, old, 10, dt, anim);
    if (S.grid_wall >= 1 || S.grid_old_a <= 0) {
        tex_free(&S.grid_old);
        S.grid_old_a = 0;
    }
}

/* The wallpaper covers what's behind the apps below the first row: the Top Shelf's picture, blurred, needn't be
 * drawn under it. */
int wall_grid_covers(void)
{
    return (S.wall_tex && S.grid_wall >= 1) || (S.grid_old && S.grid_old_a >= 1);
}

/* ...drawn over the Top Shelf's picture and its blurred copy. On the screen it's sharp, and dimmed as that copy is
 * (BLUR_DIM), so the apps stand out as before; blurred, nobody would know their own picture. In a backdrop it's at
 * the strength of the Top Shelf's pictures, so what glass refracts is the wallpaper: a tile in Clear or Tinted is
 * frosted glass over it, and a sheet, the Control Center or Recents blur it. Darkened as it's drawn, each is one
 * draw, and they fade over what's behind them. */
void draw_wall_grid(int backdrop)
{
    Uint8 shade = (Uint8)lroundf(255 * BACKDROP_IMAGE_OPACITY * (backdrop ? 1 : 1 - BLUR_DIM / 255.0f));
    if (S.grid_old) r_cover_shaded(S.grid_old, 0, 0, W, H, shade, (Uint8)(255 * S.grid_old_a));
    if (S.wall_tex) r_cover_shaded(S.wall_tex, 0, 0, W, H, shade, (Uint8)(255 * S.grid_wall));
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
    int album = S.wall_from_album;
    snprintf(was, sizeof was, "%s", S.wall_path);
    wall_set(cJSON_IsTrue(cJSON_GetObjectItem(o, "set")) ? jstr(o, "path") : "");
    wall_album(cJSON_GetObjectItem(o, "album"));
    cJSON_Delete(o);
    if (S.offscreen && wall_wanted()) wall_load(); /* (an album's comes behind other apps too: it's in when Home+ is back) */
    if (S.sheet.open && S.sheet.page == PAGE_KEYS && S.keys_for == KEYS_WALLPAPER && S.wall_path[0] && r->kind != JOB_POST) {
        S.keys_for = SRC_NONE;
        if (S.sheet.parent) settings_page(S.sheet.parent, S.sheet.parent_index);
        else sheet_dismiss();
        toast(T("Wallpaper saved"), 3000);
    } else if (strcmp(was, S.wall_path) || album != S.wall_from_album) {
        wall_rows();
    }
}

/* Next Picture's answer: the picture itself came with the "wallpaper" event, as any does, or it says why there's none */
void on_wall_next(Result *r)
{
    if (r->generation != S.wall_next) return; /* given up on: wall_action */
    S.wall_next = 0;
    cJSON *o = r->status != 200 && r->body ? cJSON_Parse(r->body) : NULL;
    const char *why = jstr(o, "errorText");
    if (r->status == 200) toast(T("Wallpaper changed"), 3000);
    else toast(why[0] ? why : T("Couldn\xE2\x80\x99t get the next picture"), 5000);
    cJSON_Delete(o);
}

/* Settings' Wallpaper row (arg 0): with none, the phone's page for a picture or an album; with one, what to do with it.
 * From that sheet: another picture or album (1), none (2: it isn't asked about first, the picture is still on the phone
 * it came from, or in its album), or the album's next photo (3: the sheet stays, for the one after). Apps Without
 * Artwork is its own action (ACT_ARTLESS, actions.c), and so is how often an album's photo changes (ACT_WALL_EVERY). */
void wall_action(int arg)
{
    int row = S.at_page == PAGE_CONFIRM ? S.at_parent_index : S.at_index; /* the Wallpaper row, to go back to */
    if (arg == 3) {
        if (S.wall_next) return; /* one's on its way */
        S.wall_next = ++S.wall_nexts;
        net_post_for("/api/wallpaper", "{\"next\":true}", TAG_WALL_NEXT, 0, S.wall_next);
        toast(T("Getting the next picture\xE2\x80\xA6"), 20000);
        return;
    }
    if (arg && S.wall_next) S.wall_next = 0, S.toast_until = SDL_GetTicks(); /* (the service gives it up as well) */
    if (arg == 2) {
        wall_set("");
        wall_album(NULL);
        net_post_for("/api/wallpaper", "{\"remove\":true}", TAG_WALLPAPER, 0, ++S.wall_req);
        settings_page(PAGE_DISPLAY, row);
    } else if (arg == 1 || !S.wall_path[0]) {
        run_action(ACT_KEYS, KEYS_WALLPAPER, NULL);
    } else {
        sheet_open(T("Wallpaper"));
        if (S.wall_from_album) {
            char from[400];
            text_fmt(from, sizeof from, T("From your Immich album \xE2\x80\x9C%s\xE2\x80\x9D."), S.wall_album);
            sheet_body(S.wall_album[0] ? from : T("From your Immich album."));
            sheet_add(T("Next Picture"), ACT_WALLPAPER, 3, 0);
            sheet_add(T("Change Album or Picture"), ACT_WALLPAPER, 1, 0);
        } else {
            sheet_body(T("Your own picture, behind your apps."));
            sheet_add(T("Choose Another Picture"), ACT_WALLPAPER, 1, 0);
        }
        sheet_add(T("Remove Wallpaper"), ACT_WALLPAPER, 2, 1);
        sheet_add(T("Cancel"), ACT_UP, 0, 0);
        S.sheet.page = PAGE_CONFIRM;
        S.sheet.parent = PAGE_DISPLAY;
        S.sheet.parent_index = row;
    }
}

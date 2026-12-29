/* Home+ native: input: the remote's keys, the Magic Remote's pointer, and where focus goes. */
#include <dlfcn.h>
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "home.h"

float top_w(void) { return S.clock_w + 24 + 14 + TOP_DOT + 5 + people_told(); }
float top_x(void) { return RIGHT - top_w() - (S.large_text ? PAD_X * (1 - fminf(1, S.cc.t)) : 0); }

/* Up into the top bar remembers the column it came from, for Down */
void enter_top(int col)
{
    S.zone = ZONE_TOP;
    S.top_col = col < 0 ? 0 : col >= COLS ? COLS - 1 : col;
}

/* the dock tile in a column, or the last tile when the row is shorter */
static int dock_tile(int col)
{
    if (col >= COLS) col = COLS - 1; /* column count changed in Settings */
    return col < S.nitems ? col : S.nitems > 0 ? S.nitems - 1 : 0;
}

/* Where the focus goes from the top bar. Down lands on the dock tile in the column it was entered from; the Control
 * Center a key opened below the first row gives it back to the tile it was on (settings_key(), cc.c) */
int top_down_tile(void) { return S.cc.from_row ? S.focus : dock_tile(S.top_col); }

/* Leave the next row offscreen at home when the dock contains captions. */
static float row_y(int row)
{
    return GRID_TOP + row * ROW_H + (S.show_names && row > 0 ? 68 : 0);
}

float grid_y(int i)
{
    return row_y(i / COLS) + S.scroll;
}

void grid_scroll_tick(float dt, int *anim)
{
    int row = S.focus / COLS;
    float target = 0;
    if (row > 0) {
        /* Bring the dock up with the grid, then scroll farther only to fit the focused row and its label. */
        float bottom = row_y(row) + GRID_H + (S.show_names || S.large_text ? 80 : 60);
        int hint = S.moving && !S.hide_hints; /* while an app is moved a capsule at the top says how to finish (draw.c) */
        target = fminf((hint ? SAFE_Y + BAR + 16 : GRID_SCROLL_TOP) - DOCK_Y, H - SAFE_Y - bottom);
        for (int i = 0; hint && i < row; i++) { /* no app rests under it: the dock stays below, a row that can't goes above */
            float y = row_y(i) + target;
            if (y < SAFE_Y + BAR + 4 && y + GRID_H > SAFE_Y - 4) target -= y + GRID_H - (SAFE_Y - 4);
        }
    }
    if (S.reduce_motion) {
        S.scroll = target;
        S.scroll_v = 0;
        S.scrolled = row > 0;
    } else {
        spring(&S.scroll, &S.scroll_v, target, 0.5f, 1.0f, dt, anim);
        approach(&S.scrolled, row > 0 ? 1.0f : 0.0f, 10, dt, anim);
    }
}

/* rect of the focused element: where a sheet grows from */
void focus_rect(float *x, float *y, float *w, float *h)
{
    if (S.zone == ZONE_TOP) {
        *x = top_x();
        *y = TOP_Y;
        *w = top_w();
        *h = BAR;
    } else if (S.zone == ZONE_INPUTS && input_rect(S.input_index, x, y, w, h)) {
    } else if (S.zone == ZONE_GRID && S.focus < S.nitems) {
        *x = LEFT + (S.focus % COLS) * (GRID_W + GAP_X);
        *y = grid_y(S.focus);
        *w = GRID_W;
        *h = GRID_H;
    } else {
        *w = 240;
        *h = 80;
        *x = (W - *w) / 2;
        *y = (H - *h) / 2;
    }
}

/* the tick for what has focus: as tvOS does, deeper on a big item (the App
 * Switcher's cards, the Top Shelf) and higher on a small one (the clock); the
 * rest, Close All among them, are medium */
int focus_tick(void)
{
    if (S.recents.open) return S.recents.close_all ? SND_TICK : SND_TICK_LARGE;
    if (S.sheet.open || S.cc.open) return SND_TICK;
    return S.zone == ZONE_TOP || S.zone == ZONE_INPUTS ? SND_TICK_SMALL : S.zone == ZONE_RAIL ? SND_TICK_LARGE : SND_TICK;
}

/* where focus is across the screen, from 0 (left) to 1 (right): sounds follow it
 * (sound.h). The App Switcher's card and a sheet are in the middle. */
float focus_x(void)
{
    float x, y, w, h;
    if (S.recents.open || S.sheet.open) return 0.5f;
    if (S.cc.open && (S.cc.on_tabs || S.cc.list)) return (RIGHT - CC_TABS_W / 2.0f) / W;
    if (S.cc.open) return cc_rect(S.cc.index, &x, &y, &w, &h) ? (x + w / 2) / W : 0.5f;
    focus_rect(&x, &y, &w, &h);
    return (x + w / 2) / W;
}

static void activate(void)
{
    if (S.zone == ZONE_TOP) {
        cc_open();
        return;
    }
    if (S.zone == ZONE_INPUTS) {
        inputs_open();
        return;
    }
    if (S.zone == 1) {
        App *a = item_app(S.focus);
        if (a && S.rail_index < S.nrail) {
            /* its server can send Jellyfin's app to a title, and Stremio Origin opens one named at its launch */
            if (S.rail_source == SRC_JELLYFIN || (S.rail_source == SRC_STREMIO && is_stremio_origin(a))) {
                resume_title(a, S.rail[S.rail_index].id, 0);
                return;
            }
            char hint[300];
            const RailItem *item = &S.rail[S.rail_index];
            const char *name = item->name;
            if (S.rail_source == SRC_FEATURED && (!strncmp(item->id, "rec:", 4) || !strncmp(item->id, "yt:", 3))) { /* the title itself */
                text_fmt(hint, sizeof hint, T("Search for \xE2\x80\x9C%s\xE2\x80\x9D in %s"), name, a->title);
                launch_recommendation(a->id, item->id, hint);
                return;
            }
            if (S.rail_source == SRC_FEATURED && S.rail_trending) { /* not the app's: just open it */
                launch(a->id, NULL);
                return;
            }
            if (S.rail_source != SRC_FEATURED) {
                open_at_title(a, name);
                return;
            }
            text_fmt(hint, sizeof hint, T("Search for \xE2\x80\x9C%s\xE2\x80\x9D in %s"), name, a->title);
            launch(a->id, hint);
            text_fmt(hint, sizeof hint, T("Opening %s. Search for \xE2\x80\x9C%s\xE2\x80\x9D."), a->title, name);
            toast(hint, 6000);
        }
        return;
    }
    if (S.moving) {
        S.moving = 0;
        save_layout();
        return;
    }
    if (S.focus < S.nitems && S.items[S.focus] < 0) {
        open_hidden_sheet();
        return;
    }
    App *a = item_app(S.focus);
    if (!a || (S.launching && SDL_GetTicks() - S.launch_at < 3000)) return; /* a second OK while it opens */
    launch(a->id, NULL);
    /* the tile breathes and says so until the app is in front (webOS takes 1-5 s) */
    char msg[200];
    text_fmt(msg, sizeof msg, T("Opening %s\xE2\x80\xA6"), a->title);
    tex_free(&S.launch_tex);
    S.launch_tex = text_render(S.f_medium, S.large_text ? 30 + S.large_text * 5 : 26, msg, GRID_W + (S.show_names ? 0 : 60), &S.launch_w, &S.launch_h);
    S.launching = 1;
    S.launch_item = S.focus;
    S.launch_at = SDL_GetTicks();
}

void move_focus(int dx, int dy)
{
    if (S.zone == ZONE_TOP) {
        if (dy > 0) { /* down: back to the app it came from */
            S.zone = ZONE_GRID;
            S.focus = top_down_tile();
        }
        return;
    }
    if (S.zone == ZONE_INPUTS) { /* the inputs' row, above the dock */
        if (dy > 0) S.zone = ZONE_GRID; /* back to the app it came from */
        else if (dy < 0) {
            if (rail_active()) S.zone = ZONE_RAIL;
            else enter_top(S.focus % COLS);
        } else if (dx && S.input_index + dx >= 0 && S.input_index + dx < S.ninputs) S.input_index += dx, input_show(S.input_index);
        return;
    }
    if (S.zone == ZONE_RAIL) { /* stepping through the carousel's titles */
        if (dy > 0) S.zone = S.ninputs ? ZONE_INPUTS : ZONE_GRID; /* back to the inputs' row, or its app */
        else if (dy < 0) enter_top(S.focus % COLS);
        else if (dx && S.rail_index + dx >= 0 && S.rail_index + dx < S.nrail) rail_focus(S.rail_index + dx);
        return;
    }
    int n = S.nitems, i = S.focus, next = i;
    if (dx) {
        next = i + dx;
        if (next < 0 || next >= n || next / COLS != i / COLS) return;
    }
    if (dy > 0) {
        next = i + COLS;
        if (next >= n) {
            if ((n - 1) / COLS > i / COLS) next = n - 1;
            else return;
        }
    }
    if (dy < 0) {
        if (i < COLS) {
            /* up from the top row: into the inputs' row, its Top Shelf carousel (the chevron), else the clock */
            if (!S.moving) {
                if (S.ninputs) {
                    S.zone = ZONE_INPUTS;
                    S.input_index = input_nearest(LEFT + (i % COLS) * (GRID_W + GAP_X) + GRID_W / 2.0f);
                } else if (rail_active()) S.zone = ZONE_RAIL;
                else enter_top(i);
            }
            return;
        }
        next = i - COLS;
    }
    if (S.moving) {
        if (S.items[next] >= 0) move_item_to(next);
        return;
    }
    S.focus = next;
}

/* LG's SDL 2.0.14 reports remote keys with the *scancode* number in keysym.sym
 * (Right arrow arrives as sym=79 = SDL_SCANCODE_RIGHT). Map those back to keycodes;
 * real keycodes (from a USB keyboard or the desktop build) pass through, and so do
 * the colour keys, which have no SDL keycode. */
static SDL_Keycode remote_key(const SDL_Keysym *ks)
{
    switch (ks->sym) {
    case SDL_SCANCODE_RIGHT: return SDLK_RIGHT;
    case SDL_SCANCODE_LEFT: return SDLK_LEFT;
    case SDL_SCANCODE_DOWN: return SDLK_DOWN;
    case SDL_SCANCODE_UP: return SDLK_UP;
    case SDL_SCANCODE_RETURN: return SDLK_RETURN;
    case SDL_SCANCODE_KP_ENTER: return SDLK_KP_ENTER;
    case SDL_SCANCODE_ESCAPE: return SDLK_ESCAPE;
    case SDL_SCANCODE_BACKSPACE: return SDLK_BACKSPACE;
    case SDL_SCANCODE_AC_BACK: return SDLK_AC_BACK;
    case WEBOS_KEY_BACK: return SDLK_AC_BACK;
    default: return ks->sym;
    }
}

int is_back(SDL_Keycode k)
{
    return k == SDLK_ESCAPE || k == SDLK_AC_BACK || k == SDLK_BACKSPACE;
}

/* A number key's digit, or -1: a keyboard's (its row or its keypad), or the remote's, whose scancode comes in sym
 * as the arrows' does (SDL_SCANCODE_1..0), told from a keyboard's space or quote (the same numbers, as keycodes)
 * by its scancode: the same, or 1 as LG's own keys' */
static int digit_key(const SDL_Keysym *ks)
{
    SDL_Keycode s = ks->sym;
    if (s >= SDLK_0 && s <= SDLK_9) return (int)(s - SDLK_0);
    if (s >= SDLK_KP_1 && s <= SDLK_KP_9) return (int)(s - SDLK_KP_1) + 1;
    if (s == SDLK_KP_0) return 0;
    if ((SDL_Keycode)ks->scancode != s && ks->scancode != 1) return -1;
    if (s >= SDL_SCANCODE_1 && s <= SDL_SCANCODE_9) return (int)(s - SDL_SCANCODE_1) + 1;
    if (s == SDL_SCANCODE_0) return 0;
    if (s >= SDL_SCANCODE_KP_1 && s <= SDL_SCANCODE_KP_9) return (int)(s - SDL_SCANCODE_KP_1) + 1;
    return s == SDL_SCANCODE_KP_0 ? 0 : -1;
}

/* keys Home+ acts on; anything else gets logged so it can be mapped */
static int is_mapped(SDL_Keycode k)
{
    switch (k) {
    case SDLK_RETURN: case SDLK_KP_ENTER: case SDLK_LEFT: case SDLK_RIGHT: case SDLK_UP: case SDLK_DOWN:
    case WEBOS_KEY_RED: case WEBOS_KEY_GREEN: case WEBOS_KEY_YELLOW: case WEBOS_KEY_BLUE:
        return 1;
    default:
        return is_back(k);
    }
}

#define PTR_TAKE_PX 40 /* pointer travel (logical px) that hands control back to it */
/* On Home, webOS 9 wakes the pointer again 0.16 s after Home+ hides it (the C3's lginput2), with no
 * deliberate move. A wake this soon after an entry is hidden again; a later one is the user's. */
#define PTR_ENTRY_HIDE_MS 1500
static int ptr_lx = -1, ptr_ly = -1; /* the pointer's last position */

void keys_take_over(void)
{
    S.ptr_mode = 0;
    S.ptr_ax = ptr_lx;
    S.ptr_ay = ptr_ly;
}

/* An arrow key hides the Magic Remote's pointer; moving the remote brings it back. LG's
 * SDL has SDL_webOSCursorVisibility (its SDL_webOS.h): looked up at run time, since the
 * vendored 2.0.14 headers and desktop SDL don't have it. */
static void pointer_visibility(SDL_bool visible)
{
    static SDL_bool (*visibility)(SDL_bool);
    static int looked;
    if (!looked) {
        void *self = dlopen(NULL, RTLD_LAZY);
        looked = 1;
        if (self) *(void **)&visibility = dlsym(self, "SDL_webOSCursorVisibility");
    }
    if (visibility) visibility(visible);
    else SDL_ShowCursor(visible ? SDL_ENABLE : SDL_DISABLE);
    S.cursor_up = visible != SDL_FALSE;
}

static void hide_pointer(void)
{
    if (S.cursor_up) pointer_visibility(SDL_FALSE);
}

/* Home can bring back the other app's cursor position. Wait for motion from a fresh
 * baseline, rather than comparing that position with where the remote was last time. */
void pointer_home(void)
{
    keys_take_over();
    S.ptr_ax = S.ptr_ay = ptr_lx = ptr_ly = -1;
    S.ptr_entry = 1;
    S.ptr_entry_at = SDL_GetTicks();
    pointer_visibility(SDL_FALSE);
}

/* webOS is reporting its cursor, not asking us to hide it again. A real show starts
 * a fresh entry baseline; repeated notifications must preserve movement progress.
 * Only a wake just after the entry is hidden again (PTR_ENTRY_HIDE_MS). */
void pointer_visibility_changed(SDL_bool visible)
{
    if (visible && S.pointer_off) {
        pointer_home();
        return;
    }
    if (visible && S.ptr_entry && !S.cursor_up)
        S.ptr_ax = S.ptr_ay = ptr_lx = ptr_ly = -1;
    if (visible && S.ptr_entry && SDL_GetTicks() - S.ptr_entry_at < PTR_ENTRY_HIDE_MS) {
        pointer_visibility(SDL_FALSE);
        return;
    }
    S.cursor_up = visible != SDL_FALSE;
}

/* the pointer moved to mx,my: 1 when it's (now) the one in charge */
int pointer_moved(int mx, int my)
{
    if (S.pointer_off) {
        if (S.cursor_up || S.ptr_mode) pointer_home();
        return 0;
    }
    ptr_lx = mx;
    ptr_ly = my;
    if (!S.ptr_entry) S.cursor_up = 1;
    if (S.ptr_mode) return 1;
    if (S.ptr_ax < 0) { /* first sighting since the keys took over: just remember it */
        S.ptr_ax = mx;
        S.ptr_ay = my;
        return 0;
    }
    int dx = mx - S.ptr_ax, dy = my - S.ptr_ay;
    /* webOS moves the cursor. Sensitivity adjusts how much travel transfers focus. */
    int travel = S.pointer_speed < 0 ? PTR_TAKE_PX * 2 : S.pointer_speed > 0 ? PTR_TAKE_PX / 2 : PTR_TAKE_PX;
    if (dx * dx + dy * dy < travel * travel) return 0; /* a hand's tremor */
    S.ptr_mode = 1;
    S.ptr_entry = 0;
    pointer_visibility(SDL_TRUE);
    return 1;
}

/* OK may still arrive as a mouse click while webOS hides the old pointer. It is the
 * focused tile's OK until actual motion has handed control back to the pointer. */
int pointer_click(int mx, int my)
{
    return S.ptr_entry ? 0 : pointer_moved(mx, my);
}

void on_key_down(SDL_KeyboardEvent *e)
{
    SDL_Keycode k = remote_key(&e->keysym);
    if (k == WEBOS_KEY_CURSOR_SHOW || k == WEBOS_KEY_CURSOR_HIDE) {
        pointer_visibility_changed(k == WEBOS_KEY_CURSOR_SHOW ? SDL_TRUE : SDL_FALSE);
        return;
    }
    if (k != SDLK_RETURN && k != SDLK_KP_ENTER) {
        keys_take_over();
        S.ok_down = S.ok_long = 0;
    }
    if (k == SDLK_LEFT || k == SDLK_RIGHT || k == SDLK_UP || k == SDLK_DOWN) {
        static Uint32 last_arrow;
        static SDL_Keycode last_key;
        Uint32 now = SDL_GetTicks();
        if (S.slow_repeat && e->repeat && k == last_key && now - last_arrow < 250) return;
        last_arrow = now;
        last_key = k;
        S.tick_armed = 1;
        hide_pointer();
    }
    if (S.logged_keys < 40 && !is_mapped(k)) {
        S.logged_keys++;
        S.last_unknown_key = (int)k;
        log_remote("unknown key sym=%d scancode=%d mod=%d", (int)k, (int)e->keysym.scancode, (int)e->keysym.mod);
    }
    if (k == SDLK_RETURN || k == SDLK_KP_ENTER) {
        if (!e->repeat && !S.ok_down) {
            S.ok_down = SDL_GetTicks();
            S.ok_long = 0;
        }
        return;
    }
    if (S.recents.open) {
        sw_key(k);
        return;
    }
    if (S.sheet.open) {
        if (design_key(k)) return;
        if (origin_key(k, digit_key(&e->keysym))) return; /* Stremio Origin's code being typed */
        if (settings_keydown(k)) return;
        if (k == SDLK_UP && S.sheet.index > 0) S.sheet.index--;
        else if (k == SDLK_DOWN && S.sheet.index < S.sheet.n - 1) S.sheet.index++;
        else if ((k == SDLK_LEFT || k == SDLK_RIGHT) && S.sheet.n > 0 && S.sheet.index >= 0 && S.sheet.index < S.sheet.n &&
                 S.sheet.it[S.sheet.index].swatches) {
            int i = S.icon_tint + (k == SDLK_RIGHT ? 1 : -1);
            if (i >= 0 && i < NTINTS) icon_tint_set(i), snd_play(focus_tick(), focus_x());
        } else if (is_back(k) && !S.sheet.locked) {
            if (S.sheet.page == PAGE_UPDATES) { updates_keep(); return; }
            if (S.sheet.page == PAGE_LANGUAGE_OFFER) { language_offer_answer(0); return; }
            if (S.sheet.page == PAGE_KEYS) keys_close();
            if (S.sheet.parent) settings_page(S.sheet.parent, S.sheet.parent_index);
            else sheet_dismiss();
        }
        return;
    }
    if (S.cc.open) {
        if (S.cc.on_tabs) cc_tabs_key(k);
        else if (S.cc.list) cc_list_key(k);
        else if (k == SDLK_LEFT) cc_move(-1, 0);
        else if (k == SDLK_RIGHT) cc_move(1, 0);
        else if (k == SDLK_UP) cc_move(0, -1);
        else if (k == SDLK_DOWN) cc_move(0, 1);
        else if (is_back(k)) {
            if (S.cc.picked >= 0) { /* put it down */
                S.cc.picked = -1;
                cc_save();
            } else if (S.cc.editing) { /* done (every change is already saved) */
                S.cc.editing = 0;
                cc_pack();
                if (S.cc.index >= S.cc.n) S.cc.index = S.cc.n ? S.cc.n - 1 : 0;
            } else {
                cc_close();
            }
        }
        return;
    }
    switch (k) {
    case SDLK_LEFT: move_focus(-1, 0); break;
    case SDLK_RIGHT: move_focus(1, 0); break;
    case SDLK_UP:
        if (S.zone == ZONE_TOP && !e->repeat) cc_open(), snd_play(SND_SELECT, focus_x()); /* there's nothing above the top bar but this */
        else move_focus(0, -1);
        break;
    case SDLK_DOWN: move_focus(0, 1); break;
    /* colour keys: Recents, Settings, the focused app's options, move it (again: done) */
    case WEBOS_KEY_RED: if (!S.moving) sw_open(); break;
    case WEBOS_KEY_GREEN: if (!S.moving) open_settings_sheet(); break;
    case WEBOS_KEY_YELLOW: if (!S.moving) open_app_sheet(); break;
    case WEBOS_KEY_BLUE:
        if (S.moving) { S.moving = 0; save_layout(); }
        else if (S.zone == ZONE_GRID && item_app(S.focus)) S.moving = 1;
        break;
    default:
        if (is_back(k)) {
            if (S.zone != ZONE_GRID) S.zone = ZONE_GRID;
            else if (S.moving) { S.moving = 0; save_layout(); }
            else if (S.focus) S.focus = 0;
            else sw_open(); /* already home: Back shows what's open */
        }
    }
}

/* OK let go (the remote's key, or the pointer's click): select what has focus. */
void ok_release(void)
{
    int was_long = S.ok_long;
    S.ok_down = 0;
    if (was_long) return;
    snd_play(SND_SELECT, focus_x());
    if (S.recents.open) {
        sw_ok();
    } else if (S.sheet.open) {
        if (S.sheet.split && S.sheet.side) { /* Settings' list of pages: into the one on show */
            settings_enter();
            return;
        }
        if (!S.sheet.n) return; /* "Setting up…": nothing to press */
        SheetItem it = S.sheet.it[S.sheet.index];
        S.at_page = S.sheet.page; /* a Settings action rebuilds its page in place */
        S.at_index = S.sheet.index;
        S.at_parent_index = S.sheet.parent_index;
        if (!S.at_page || it.act == ACT_CANCEL || it.act == ACT_LAUNCH_ID) sheet_dismiss(); /* else its page is rebuilt */
        if (it.act == ACT_LAUNCH_ID) launch(it.id, NULL);
        else run_action(it.act, it.arg, it.id);
    } else if (S.cc.open) {
        cc_activate();
    } else {
        activate();
    }
}

void on_key_up(SDL_KeyboardEvent *e)
{
    SDL_Keycode k = remote_key(&e->keysym);
    if ((k != SDLK_RETURN && k != SDLK_KP_ENTER) || !S.ok_down) return;
    ok_release();
}

static int hit_item(int mx, int my)
{
    for (int i = 0; i < S.nitems; i++) {
        float x = LEFT + (i % COLS) * (GRID_W + GAP_X);
        float y = grid_y(i);
        int pad = S.strong_focus ? 16 : 0;
        int below = S.show_names && y + GRID_H > 0 ? ROW_H - GRID_H - 16 : pad;
        if (mx >= x - pad && mx < x + GRID_W + pad && my >= y - pad && my < y + GRID_H + below) return i;
    }
    return -1;
}


/* A sheet's button under the pointer (-1: none); *outside: not on the panel at all.
 * Mirrors draw_sheet()'s layout, from where the panel was last drawn. */
int sheet_button_at(int mx, int my, int *outside)
{
    *outside = mx < S.sheet.px || mx > S.sheet.px + S.sheet.pw || my < S.sheet.py || my > S.sheet.py + S.sheet.ph;
    if (*outside || !S.sheet.n || S.sheet.split) return -1;
    int nfoot = sheet_footer(), nlist = S.sheet.n - nfoot, rows = sheet_rows(nfoot);
    float step = SHEET_BH + SHEET_GAP, y0 = S.sheet.py + sheet_head(), list_h = rows * step;
    if (mx < S.sheet.px + PAD || mx > S.sheet.px + S.sheet.pw - PAD) return -1;
    if (my >= y0 && my < y0 + list_h) {
        float r = (my - y0) / step + S.sheet.scroll;
        int i = (int)floorf(r);
        if (r - i <= SHEET_BH / step && i >= 0 && i < nlist) return i;
        return -1;
    }
    for (int k = 0; k < nfoot; k++) {
        float fy = y0 + list_h + k * step;
        if (my >= fy && my < fy + SHEET_BH) return nlist + k;
    }
    return -1;
}

/* What's under the pointer; with apply, it gets focus (as if the remote moved
 * there). Returns 1 when it's something OK would act on. */
int pointer_at(int mx, int my, int apply)
{
    if (S.recents.open) {
        if (S.recents.zooming) return 0;
        if (S.people.choosing || S.watch.on) { /* a person, or a title */
            int i = S.people.choosing ? choose_at(mx, my) : watch_at(mx, my);
            if (i < 0) return 0;
            if (apply && S.people.choosing) S.people.index = i;
            else if (apply && S.recents.index != i) S.recents.index = i, S.watch.moved = 1;
            return 1;
        }
        if (!S.recents.n) return 0;
        float bx = (W - 360) / 2.0f, by = H - SAFE_Y - SHEET_BH; /* Close All */
        if (mx >= bx && mx < bx + 360 && my >= by && my < by + SHEET_BH) {
            if (apply) S.recents.close_all = 1;
            return 1;
        }
        for (int i = 0; i < S.recents.n; i++) {
            float cx = W / 2.0f + S.recents.c[i].x * SW_PITCH;
            if (fabsf(mx - cx) < SW_W * 0.42f && fabsf((float)(my - SW_CY)) < SW_H * 0.42f) {
                if (apply) S.recents.index = i, S.recents.close_all = 0;
                return 1;
            }
        }
        return 0;
    }
    if (S.sheet.open) {
        int hit = design_hit(mx, my, apply);
        if (hit >= 0) return hit;
        if (S.sheet.split) return settings_pointer(mx, my, apply);
        int outside, i = sheet_button_at(mx, my, &outside);
        if (i >= 0 && S.sheet.it[i].keypad) { /* the code sheet's keys: the one under it */
            int key = keypad_at((float)mx);
            if (key < 0) return 0;
            if (apply) S.sheet.index = i, S.origin_key = key;
            return 1;
        }
        if (i >= 0 && apply) S.sheet.index = i;
        return i >= 0;
    }
    if (S.cc.open) {
        if (S.cc.picked >= 0) return 1; /* OK anywhere puts the moved control down */
        int tab = S.cc.editing ? -1 : cc_tab_at(mx, my);
        if (tab >= 0) {
            if (apply) S.cc.on_tabs = 1, cc_tab(tab);
            return 1;
        }
        if (S.cc.list) {
            int hit = cc_list_pointer(mx, my, apply);
            if (hit && apply) S.cc.on_tabs = 0;
            return hit;
        }
        float px = mx, py = my;
        cc_pointer_coords(&px, &py);
        for (int i = 0; i < S.cc.n + (S.cc.editing ? 2 : 0); i++) {
            float x, y, w, h;
            if (!cc_rect(i, &x, &y, &w, &h)) continue;
            if (px >= x && px < x + w && py >= y && py < y + h) {
                if (apply && S.cc.index != i) S.cc.index = i, cc_problem(NULL);
                if (apply) S.cc.on_tabs = 0;
                return 1;
            }
        }
        return 0;
    }
    if (S.moving) return 1; /* OK anywhere puts the moved app down */
    if (S.scrolled < 0.5f) { /* the top bar is only there at the top */
        if (mx >= top_x() && mx < top_x() + top_w() && my >= TOP_Y && my < TOP_Y + BAR) {
            if (apply && S.zone != ZONE_TOP) enter_top(S.focus % COLS);
            return 1;
        }
    }
    if (S.scrolled < 0.5f && S.ninputs) { /* the inputs' row */
        int c = input_at(mx, my);
        if (c >= 0) {
            if (apply) S.zone = ZONE_INPUTS, S.input_index = c;
            return 1;
        }
    }
    int h = hit_item(mx, my);
    if (h < 0) return 0;
    if (apply) {
        S.focus = h;
        S.zone = ZONE_GRID;
        /* the light comes from where the pointer is, relative to the tile */
        float dx = mx - (LEFT + (h % COLS) * (GRID_W + GAP_X) + GRID_W / 2.0f);
        float dy = my - (grid_y(h) + GRID_H / 2.0f);
        float l = sqrtf(dx * dx + dy * dy);
        if (l > 8) {
            S.ptr_x = dx / l;
            S.ptr_y = dy / l;
            S.ptr_at = SDL_GetTicks();
        }
    }
    return 1;
}

/* window -> logical coordinates (the GL drawable may not be 1920x1080) */
void to_logical(int *x, int *y)
{
    int ww, wh;
    SDL_GetWindowSize(S.win, &ww, &wh);
    if (ww > 0 && wh > 0) {
        *x = *x * W / ww;
        *y = *y * H / wh;
    }
}

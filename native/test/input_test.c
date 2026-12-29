/* Input handoff on return: real input.c/idle.c, with the service and perf calls stood in. */
#include <stdio.h>
#include <string.h>
#include <time.h>
#include "home.h"

static time_t clock_at = 1798000000; /* (40 s into a minute, in December 2026) */
time_t time(time_t *t)
{
    if (t) *t = clock_at;
    return clock_at;
}

State S;
static int asked_all;
void request_data(void) { S.asked_all_at = SDL_GetTicks() | 1; asked_all++; }
void setup_retry_now(void) {}
void perf_check(void) {}
void perf_back(void) {}
void origin_back(void) {}
void perf_memory(const char *when) { (void)when; }
void sw_reset(void) {}
void snd_suspend(void) {}
int snd_active(void) { return 0; }
void shelf_load(void) {}
int shelf_jump(void) { return 0; }
void r_tex_free(Tex **t) { if (t) *t = NULL; }
int pic_rail(int i) { (void)i; return 0; }
static int wall_is_wanted, wall_kept = -1; /* what wallpaper.c would say, and what idle.c told it */
int wall_wanted(void) { return wall_is_wanted; }
void wall_release(int keep) { wall_kept = keep; }
void text_forget(void) {}
App *item_app(int item) { (void)item; return NULL; }
void sw_key(SDL_Keycode k) { (void)k; }
int origin_key(SDL_Keycode k, int digit) { (void)k; (void)digit; return 0; }
static int custom_sheet;
int design_key(SDL_Keycode k) { return custom_sheet && k == SDLK_DOWN; }
int design_hit(int mx, int my, int apply)
{
    if (!custom_sheet) return -1;
    if (mx < 50 || my < 50) return 0;
    if (apply) S.sheet.index = 2;
    return 1;
}
int settings_pointer(int mx, int my, int apply) { (void)mx; (void)my; (void)apply; return 0; }
int sheet_rows(int nfoot) { (void)nfoot; return 0; }
float sheet_head(void) { return 0; }
int sheet_footer(void) { return 0; }
int cc_list_pointer(float mx, float my, int apply) { (void)mx; (void)my; (void)apply; return 0; }
void cc_pointer_coords(float *x, float *y) { (void)x; (void)y; }
void cc_problem(const char *text) { (void)text; }
int keypad_at(float mx) { (void)mx; return -1; }
int settings_keydown(SDL_Keycode k) { (void)k; return 0; }
void icon_tint_set(int i) { (void)i; }
void snd_play(int which, float x) { (void)which; (void)x; }
void updates_keep(void) {}
void language_offer_answer(int use) { (void)use; }
void keys_close(void) {}
void settings_page(int page, int index) { (void)page; (void)index; }
void sheet_dismiss(void) {}
void cc_list_key(SDL_Keycode k) { (void)k; }
void cc_move(int dx, int dy) { (void)dx; (void)dy; }
void cc_save(void) {}
void cc_pack(void) {}
void cc_close(void) {}
static int cc_opened;
void cc_open(void) { cc_opened++; }
int cc_rect(int i, float *x, float *y, float *w, float *h) { (void)i; (void)x; (void)y; (void)w; (void)h; return 0; }
void sw_open(void) {}
void watch_open(void) {}
int watch_at(int mx, int my) { (void)mx; (void)my; return -1; }
float people_told(void) { return 0; }
void cc_tab(int tab) { S.cc.tab = tab; }
void cc_tabs_key(SDL_Keycode k) { (void)k; }
int cc_tab_at(int mx, int my) { (void)mx; (void)my; return -1; }
int choose_at(int mx, int my) { (void)mx; (void)my; return -1; }
void open_settings_sheet(void) {}
void open_app_sheet(void) {}
void save_layout(void) {}
void move_item_to(int to) { (void)to; }
static int has_titles;
int rail_active(void) { return has_titles; }
void rail_focus(int i) { (void)i; }
void log_remote(const char *fmt, ...) { (void)fmt; }
static int told; /* how often the service was told that nobody's at the remote, and with what */
static char told_with[96];
void net_post(const char *path, const char *body, int tag)
{
    (void)tag;
    snprintf(told_with, sizeof told_with, "%s %s", path, body);
    told++;
}
/* the inputs' row (inputs.c): capsules 200 px wide from the dock's left, as many as S.ninputs */
int input_rect(int i, float *x, float *y, float *w, float *h)
{
    if (i < 0 || i >= S.ninputs) return 0;
    *x = LEFT + i * 220, *y = INPUTS_Y, *w = 200, *h = INPUTS_H;
    return 1;
}
int input_nearest(float cx) { int i = (int)((cx - LEFT) / 220); return i < 0 ? 0 : i >= S.ninputs ? S.ninputs - 1 : i; }
int input_at(int mx, int my) { (void)mx; (void)my; return -1; }
int input_last_shown(void) { return S.ninputs - 1; }
void input_show(int i) { (void)i; }

#ifdef INPUT_WEBOS_CURSOR
static int visible = 1;
SDL_bool SDL_webOSCursorVisibility(SDL_bool show)
{
    visible = show;
    return SDL_TRUE;
}
static void cursor_set(int show) { visible = show; }
static int cursor_hidden(void) { return !visible; }
#else
static void cursor_set(int show) { SDL_ShowCursor(show ? SDL_ENABLE : SDL_DISABLE); }
static int cursor_hidden(void) { return SDL_ShowCursor(SDL_QUERY) == SDL_DISABLE; }
#endif

static int failures;
static void check(int good, const char *what)
{
    if (!good) { printf("  FAIL: %s\n", what); failures++; }
}

static void returning(void)
{
    memset(&S, 0, sizeof S);
    S.setup = SETUP_DONE;
    S.offscreen = 1;
    S.ptr_mode = S.cursor_up = 1;
    S.ptr_ax = 200; S.ptr_ay = 800;
    cursor_set(1);
    come_back();
}

int main(void)
{
    SDL_setenv("SDL_VIDEODRIVER", "d" "ummy", 1);
    if (SDL_Init(SDL_INIT_VIDEO)) { printf("SDL: %s\n", SDL_GetError()); return 1; }
    returning();
    check(!S.ptr_mode, "returning puts the keys in charge");
    check(cursor_hidden(), "returning hides the inherited system cursor");
    check(!pointer_moved(1500, 900), "the first position after another app is a baseline, not movement");
    check(!pointer_click(400, 200), "an inherited click uses D-pad focus regardless of its coordinates");
    check(!pointer_moved(1510, 900), "small movement does not take over");
    check(pointer_moved(1550, 900), "deliberate movement still enables the pointer");
    check(!cursor_hidden(), "deliberate motion restores cursor visibility");
    come_back();
    check(S.ptr_mode, "duplicate foreground notifications do not reset an active pointer");
    check(asked_all == 1, "nor ask for everything again");
    S.offscreen = 1;
    come_back();
    check(asked_all == 2, "another return does");
    S.asked_all_at = (SDL_GetTicks() - 1500) | 1;
    come_back();
    check(asked_all == 3, "and so does one webOS never said it had left for");
    S.asked_all_at = SDL_GetTicks() + 1; /* (its last bit is set, so it can be a moment ahead) */
    come_back();
    check(asked_all == 3, "but not one of the same moment");
    pointer_moved(1500, 900), pointer_moved(1700, 900);
    pointer_moved(200, 800);
    keys_take_over();
    cursor_set(0); S.cursor_up = 0; /* the arrow hid it; movement must show it again */
    check(pointer_moved(250, 800), "ordinary pointer takeover still works after an arrow");
    check(!cursor_hidden(), "ordinary pointer takeover restores visibility too");
    memset(&S, 0, sizeof S);
    cursor_set(1);
    pointer_home();
    check(cursor_hidden() && !S.ptr_mode && S.ptr_entry, "cold entry starts with D-pad too");
    returning();
    S.zone = ZONE_GRID;
    S.focus = 3;
    check(!pointer_moved(200, 800), "inherited position before cursor notification stays a baseline");
    cursor_set(1); /* webOS 9 wakes its pointer again just after the entry hid it */
    pointer_visibility_changed(SDL_TRUE);
    check(cursor_hidden() && !S.cursor_up, "a wake just after the entry is hidden again");
    check(S.ptr_entry && !S.ptr_mode && S.focus == 3, "and keeps D-pad entry and focus");
    cursor_set(1);
    pointer_visibility_changed(SDL_TRUE);
    check(cursor_hidden() && !S.cursor_up, "so is another wake that soon");
    S.ptr_entry_at = SDL_GetTicks() - 10000; /* a while later */
    cursor_set(1); /* webOS has made its pointer available again */
    pointer_visibility_changed(SDL_TRUE);
    check(!cursor_hidden() && S.cursor_up, "a later cursor-show notification is observed without hiding it again");
    check(S.ptr_entry && !S.ptr_mode && S.focus == 3, "cursor-show keeps D-pad entry and focus");
    check(!pointer_moved(1500, 900), "cursor-show starts a fresh movement baseline");
    check(S.cursor_up, "entry motion preserves the observed cursor visibility");
    check(!pointer_click(400, 200), "cursor-show alone does not redirect OK to pointer coordinates");
    pointer_visibility_changed(SDL_TRUE);
    check(!pointer_moved(1510, 900), "repeated cursor-show still ignores small movement");
    pointer_visibility_changed(SDL_TRUE);
    check(pointer_moved(1550, 900), "repeated cursor-show does not reset deliberate movement progress");
    check(!cursor_hidden() && S.cursor_up && !S.ptr_entry, "pointer handoff remains visible and ends entry mode");
    cursor_set(0);
    pointer_visibility_changed(SDL_FALSE);
    check(!S.cursor_up && cursor_hidden(), "cursor-hide notification records the system visibility");
    pointer_home(); /* Home, with the remote pointed at once */
    cursor_set(1);
    pointer_visibility_changed(SDL_TRUE);
    check(cursor_hidden(), "a wake just after Home is hidden again even while the remote moves");
    check(!pointer_moved(600, 300), "its first position is a baseline");
    check(pointer_moved(640, 300), "deliberate movement just after Home still enables the pointer");
    check(!cursor_hidden() && S.cursor_up && !S.ptr_entry, "and shows it");
    pointer_visibility_changed(SDL_TRUE);
    check(!cursor_hidden() && S.cursor_up, "once the pointer has control, a wake isn't hidden again");
    keys_take_over();
    cursor_set(0); S.cursor_up = 0; /* an arrow hid it */
    cursor_set(1);
    pointer_visibility_changed(SDL_TRUE);
    check(!cursor_hidden() && S.cursor_up, "after an arrow, a wake is the user's, however soon");
    pointer_home();
    check(!pointer_moved(1000, 600), "a short pointer wake still needs a fresh baseline");
    check(!pointer_moved(1024, 618), "thirty pixels of hand movement leave D-pad focus alone");
    check(pointer_moved(1040, 600), "forty pixels enable the pointer after entry");
    check(!cursor_hidden() && !S.ptr_entry, "a deliberate movement shows the pointer");
    keys_take_over();
    cursor_set(0); S.cursor_up = 0;
    check(!pointer_moved(1064, 618), "thirty pixels after an arrow still leave keys in charge");
    check(pointer_moved(1080, 600), "forty pixels restore pointing after an arrow too");

    S.pointer_speed = -1;
    pointer_home();
    pointer_moved(300, 200);
    check(!pointer_moved(360, 200) && pointer_moved(380, 200), "low sensitivity waits for 80 pixels of travel");
    S.pointer_speed = 1;
    keys_take_over();
    check(pointer_moved(400, 200), "high sensitivity takes over after 20 pixels");
    S.pointer_off = 1;
    pointer_visibility_changed(SDL_TRUE);
    check(!pointer_moved(880, 400) && !pointer_click(140, 880) && !S.ptr_mode && cursor_hidden(),
          "D-pad only keeps the pointer hidden and sends OK to focus");

    /* go_offscreen clears held OK / pointer press state; arrow/Back key clears held OK */
    memset(&S, 0, sizeof S);
    S.ok_down = SDL_GetTicks() | 1;
    S.ok_long = 1;
    S.ptr_press = 1;
    S.ptr_dismiss = 1;
    go_offscreen();
    check(!S.ok_down && !S.ok_long && !S.ptr_press && !S.ptr_dismiss, "go_offscreen clears held OK and pointer press state");

    /* As Home+ hides, the wallpaper's picture is kept only if what Home+ comes back to wants it (a page of the Top
     * Shelf's, or the apps below the first row: wallpaper.c says which), an app opened from it in front or not */
    for (int away = 0; away < 2; away++)
        for (int wanted = 0; wanted < 2; wanted++) {
            memset(&S, 0, sizeof S);
            S.away = away;
            wall_is_wanted = wanted, wall_kept = -1;
            go_offscreen();
            check(wall_kept == wanted, "hidden, the wallpaper is kept only if what Home+ comes back to wants it");
        }
    wall_is_wanted = 0;

    memset(&S, 0, sizeof S);
    S.ok_down = SDL_GetTicks() | 1;
    S.ok_long = 0;
    SDL_KeyboardEvent ke = { 0 };
    ke.keysym.sym = SDLK_RIGHT;
    on_key_down(&ke);
    check(!S.ok_down && !S.ok_long, "arrow key cancels held OK so long-press does not fire on next tile");

    S.nitems = 8;
    S.slow_repeat = 1;
    on_key_down(&ke);
    ke.repeat = 1;
    on_key_down(&ke);
    check(S.focus == 1, "slow repeat suppresses an immediate repeated arrow");
    ke.repeat = 0;
    on_key_down(&ke);
    check(S.focus == 2, "slow repeat never discards a new press");
    S.slow_repeat = 0;
    ke.repeat = 1;
    on_key_down(&ke);
    check(S.focus == 3, "standard repeat honours each arrow");

    /* Up again on the top bar opens the Control Center, but not Up held down on the way there */
    int zone = S.zone;
    S.zone = ZONE_TOP;
    ke.keysym.sym = SDLK_UP;
    on_key_down(&ke);
    check(!cc_opened && S.zone == ZONE_TOP, "Up held down stops at the top bar");
    ke.repeat = 0;
    on_key_down(&ke);
    check(cc_opened == 1, "a new press opens the Control Center");
    ke.keysym.sym = SDLK_RIGHT;
    ke.repeat = 1;
    S.zone = zone;

    for (int cols = 4; cols <= 6; cols++) {
        S.columns = cols;
        S.nitems = cols + 2;
        int bottom = DOCK_Y + DOCK_H;
        S.show_names = 1;
        for (int size = 0; size < 3; size++) {
            S.large_text = size;
            int caption = GRID_TOP + GRID_H + NAME_CENTER;
            check(DOCK_Y + DOCK_H == bottom && bottom <= H - SAFE_Y, "app names stay inside the safe dock");
            check(caption - 13 - 4*size >= GRID_TOP + GRID_H + 30 && caption + 13 + 4*size <= bottom - 24,
                  "always-visible captions clear the focus ring and the lower glass edge");
            check(grid_y(cols) > H, "names leave the next row below the screen");
        }
        S.large_text = 0;
        S.focus = cols - 1;
        move_focus(1, 0);
        check(S.focus == cols - 1, "right at the end of a row does not wrap");
        float x, y, w, h;
        focus_rect(&x, &y, &w, &h);
        check(grid_y(cols) > H, "always-visible names keep the next row clear of the dock");
        check(x + w <= RIGHT && x + w >= RIGHT - PAD_X - 4 && y == GRID_TOP, "last tile fits the dock");
        S.focus = 0;
        check(pointer_at(x + w/2, y + h + 45, 1) && S.focus == cols - 1, "clicking a visible app name targets that tile");
        move_focus(0, 1);
        check(S.focus == cols + 1, "Down clamps to the last item on a short row");
        float dock_gap = grid_y(cols) - grid_y(0);
        int anim = 0;
        grid_scroll_tick(1.0f / 60, &anim);
        check(anim && S.scroll < 0 && fabsf(grid_y(cols) - grid_y(0) - dock_gap) < 0.01f,
              "the dock and the other rows keep their spacing during the scroll");
        S.reduce_motion = 1;
        grid_scroll_tick(0, &anim);
        check(DOCK_Y + S.scroll == GRID_SCROLL_TOP && S.scroll_v == 0, "the dock settles near the top even with only two rows");
        focus_rect(&x, &y, &w, &h);
        check(pointer_at(x + w/2, y + h/2, 1) && S.focus == cols + 1, "scrolled drawing and pointer geometry agree");

        S.nitems = 5 * cols;
        S.focus = 4 * cols;
        grid_scroll_tick(0, &anim);
        check(DOCK_Y + S.scroll < GRID_SCROLL_TOP && grid_y(S.focus) + GRID_H + 80 == H - SAFE_Y,
              "a deeper row scrolls only far enough to keep its label visible");
        S.moving = 1;
        int under = 0, unseen = 0;
        for (int names = 0; names < 2; names++)
            for (S.large_text = 0; S.large_text < 3; S.large_text++)
                for (int row = 1; row < 8; row++) {
                    S.show_names = names, S.nitems = 8 * cols, S.focus = row * cols;
                    grid_scroll_tick(0, &anim);
                    for (int r = 0; r <= row; r++) under += grid_y(r * cols) < SAFE_Y + BAR && grid_y(r * cols) + GRID_H > SAFE_Y;
                    unseen += grid_y(S.focus) < SAFE_Y + BAR || grid_y(S.focus) + GRID_H > H - SAFE_Y;
                }
        check(!under && !unseen, "while an app is moved, none lies under the hint at the top and the moved one is in view");
        S.moving = S.large_text = 0;
        S.show_names = 1;
        S.nitems = cols + 2;
        S.focus = cols + 1;
        move_focus(0, -1);
        grid_scroll_tick(0, &anim);
        check(S.focus == 1 && S.scroll == 0 && S.scrolled == 0, "Up preserves the column and restores the Top Shelf");
        S.reduce_motion = 0;
    }
    has_titles = 1;
    move_focus(0, -1);
    check(S.zone == ZONE_RAIL, "Up enters an active carousel before the clock");
    move_focus(0, -1);
    check(S.zone == ZONE_TOP, "Up again reaches Control Center at the clock");
    move_focus(0, 1);
    has_titles = 0;
    move_focus(0, -1);
    check(S.zone == ZONE_TOP, "without titles, one Up reaches the clock");
    move_focus(1, 0);
    move_focus(-1, 0);
    check(S.zone == ZONE_TOP, "Left and Right stay on it: it's one thing, the time and the picture");
    float bar_x, bar_y, bar_w, bar_h;
    focus_rect(&bar_x, &bar_y, &bar_w, &bar_h);
    check(bar_x == top_x() && bar_w == top_w() && bar_x + bar_w == RIGHT && bar_h == BAR, "the whole of it has the focus");
    check(pointer_at(RIGHT - 20, TOP_Y + BAR / 2, 1) && S.zone == ZONE_TOP && pointer_at(top_x() + 24, TOP_Y + BAR / 2, 1),
          "and is one target for the pointer");
    /* the inputs' row (Settings -> Display & OLED -> Inputs Row): between the dock and the carousel */
    move_focus(0, 1);
    S.zone = ZONE_GRID;
    S.ninputs = 2;
    S.focus = 0;
    has_titles = 1;
    move_focus(0, -1);
    check(S.zone == ZONE_INPUTS && S.input_index == 0, "with the inputs' row, Up from the dock lands on the capsule above");
    move_focus(1, 0);
    check(S.input_index == 1, "Right steps along the row");
    move_focus(1, 0);
    check(S.input_index == 1, "and stops at its end");
    move_focus(0, -1);
    check(S.zone == ZONE_RAIL, "Up from the row enters the carousel");
    move_focus(0, 1);
    check(S.zone == ZONE_INPUTS, "Down from the carousel comes back to the row");
    move_focus(0, 1);
    check(S.zone == ZONE_GRID && S.focus == 0, "Down again returns to the app it came from");
    S.ninputs = 0;
    has_titles = 0;
    enter_top(5);
    S.columns = 4;
    check(top_down_tile() == 3, "changing columns from Settings clamps the remembered dock column");
    int was = S.focus;
    S.focus = 9;
    S.cc.from_row = 1; /* (cc.c: a key opened the Control Center with the focus below the first row) */
    check(top_down_tile() == 9, "opened by a key below the first row, the tile marked is the one the focus goes back to");
    S.cc.from_row = 0;
    S.focus = was;
    check(top_down_tile() == 3, "and from the clock again, the dock tile in its column");

    custom_sheet = S.sheet.open = 1;
    S.sheet.n = 3;
    ke.keysym.sym = SDLK_DOWN;
    ke.repeat = 0;
    on_key_down(&ke);
    check(S.sheet.index == 0, "special sheet arrows precede ordinary list navigation");
    check(!pointer_at(10, 10, 1) && pointer_at(100, 100, 0) && S.sheet.index == 0, "special sheet pointer probe leaves focus alone");
    check(pointer_at(100, 100, 1) && S.sheet.index == 2, "special sheet click chooses a custom target");
    custom_sheet = 0;

    memset(&S, 0, sizeof S);
    S.ok_down = S.last_input = SDL_GetTicks() | 1;
    S.orbit_off = 1;
    S.hold_ms = 950; /* longer than default LONG_PRESS_MS (650), below the 1005 ms clock-minute floor */
    int w_hold = next_wake_ms();
    check(w_hold > 900 && w_hold < 960, "a longer OK hold also reschedules the idle wait");

    S.ok_down = 0;
    S.drawn_at = SDL_GetTicks();
    S.trial_end = S.drawn_at + 12500;
    int w_trial = next_wake_ms();
    check(w_trial > 450 && w_trial <= 500, "Home trial wakes on the next change of displayed seconds");
    S.trial_end = S.drawn_at + 350;
    w_trial = next_wake_ms();
    check(w_trial > 300 && w_trial <= 350, "Home trial wakes on expiry");
    S.trial_end = (S.drawn_at - 2) | 1; /* tick zero means no timer, including during the first millisecond */
    check(next_wake_ms() == 0, "an expired Home trial redraws immediately");

    /* next_wake_ms includes Recents empty auto-close, launch timeout, and respects orbit_off / onboarded */
    memset(&S, 0, sizeof S);
    S.setup = SETUP_DONE;
    S.onboarded = 1;
    S.last_input = SDL_GetTicks();
    S.orbit_off = 1;
    S.recents.open = 1;
    S.recents.empty_at = SDL_GetTicks() | 1;
    int w_empty = next_wake_ms();
    check(w_empty >= 0 && w_empty <= 520, "next_wake_ms wakes within 500 ms for empty Recents auto-close");

    memset(&S, 0, sizeof S);
    S.setup = SETUP_DONE;
    S.onboarded = 1;
    S.last_input = SDL_GetTicks();
    S.launching = 1;
    S.launch_at = SDL_GetTicks();
    int w_launch = next_wake_ms();
    check(w_launch >= 0 && w_launch <= 10100, "next_wake_ms wakes for 10 s launch timeout");

    memset(&S, 0, sizeof S);
    S.setup = SETUP_DONE;
    S.onboarded = 0; /* not onboarded yet: stale updates_poll must not force 0 ms busy-loop */
    S.last_input = SDL_GetTicks();
    S.updates_poll = SDL_GetTicks() - 1000;
    int w_unonboarded = next_wake_ms();
    check(w_unonboarded > 0, "next_wake_ms ignores updates_poll before onboarding");

    /* the clock on screen: its next minute. As the TV starts its own may not be set yet, so it's looked at often */
    memset(&S, 0, sizeof S);
    S.orbit_off = 1;
    S.last_input = SDL_GetTicks();
    int w_minute = next_wake_ms();
    check(w_minute == 20005, "the clock's next minute");
    clock_at = 1672531223; /* 2023-01-01 00:00:23 */
    check(next_wake_ms() == 1000, "a clock that isn't set yet is looked at each second");
    S.pics_again = SDL_GetTicks() + 500;
    int w_pics = next_wake_ms();
    check(w_pics > 300 && w_pics <= 500, "and the pictures that couldn't be had are asked for again at their time");
    S.offscreen = 1;
    S.pics_again = SDL_GetTicks() | 1;
    check(next_wake_ms() == 100, "neither while hidden: only the pump, as ever");

    /* nobody at the remote: the service is told once it has asked, 5 s after the last press */
    memset(&S, 0, sizeof S);
    clock_at = 1798000000;
    S.orbit_off = 1;
    S.last_input = SDL_GetTicks() - 60000;
    rest_tell();
    check(!told, "it's told nothing unasked");
    S.rest_asked = 1;
    S.last_input = SDL_GetTicks() - 4000;
    rest_tell();
    int w_rest = next_wake_ms();
    check(!told && w_rest > 800 && w_rest <= 1001, "4 s after a press it isn't yet, and the launcher wakes for it");
    S.last_input = SDL_GetTicks() - 5000;
    check(next_wake_ms() == 20005, "from then on nothing is to be waited for");
    S.offscreen = 1;
    rest_tell();
    S.offscreen = 0;
    S.launching = 1;
    rest_tell();
    S.launching = 0;
    S.rail_next = SDL_GetTicks() + 1000;
    rest_tell();
    check(!told && S.rest_asked, "nor while hidden, with an app on its way, or right before the Top Shelf turns");
    S.rail_next = SDL_GetTicks() + 9000;
    rest_tell();
    check(told == 1 && !strcmp(told_with, "/api/overlay {\"event\":\"rest\"}"), "between two turns it is");
    rest_tell();
    check(told == 1, "once");
    S.rest_asked = 1;
    S.rail_next = SDL_GetTicks() - 3000;
    rest_tell();
    check(told == 2, "a turn that waits for its picture doesn't hold it up");

    SDL_Quit();
    printf(failures ? "input: %d failed\n" : "input: all passed\n", failures);
    return failures != 0;
}

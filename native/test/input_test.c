/* Input handoff on return: real input.c/idle.c, with the service and perf calls stood in. */
#include <stdio.h>
#include <string.h>
#include "home.h"

State S;
void request_data(void) {}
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
App *item_app(int item) { (void)item; return NULL; }
void sw_key(SDL_Keycode k) { (void)k; }
int origin_key(SDL_Keycode k, int digit) { (void)k; (void)digit; return 0; }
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
int cc_rect(int i, float *x, float *y, float *w, float *h) { (void)i; (void)x; (void)y; (void)w; (void)h; return 0; }
void sw_open(void) {}
void open_settings_sheet(void) {}
void open_app_sheet(void) {}
void save_layout(void) {}
void move_item_to(int to) { (void)to; }
int rail_active(void) { return 0; }
void rail_focus(int i) { (void)i; }
void log_remote(const char *fmt, ...) { (void)fmt; }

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

    /* go_offscreen clears held OK / pointer press state; arrow/Back key clears held OK */
    memset(&S, 0, sizeof S);
    S.ok_down = SDL_GetTicks() | 1;
    S.ok_long = 1;
    S.ptr_press = 1;
    S.ptr_dismiss = 1;
    go_offscreen();
    check(!S.ok_down && !S.ok_long && !S.ptr_press && !S.ptr_dismiss, "go_offscreen clears held OK and pointer press state");

    memset(&S, 0, sizeof S);
    S.ok_down = SDL_GetTicks() | 1;
    S.ok_long = 0;
    SDL_KeyboardEvent ke = { 0 };
    ke.keysym.sym = SDLK_RIGHT;
    on_key_down(&ke);
    check(!S.ok_down && !S.ok_long, "arrow key cancels held OK so long-press does not fire on next tile");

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

    SDL_Quit();
    printf(failures ? "input: %d failed\n" : "input: all passed\n", failures);
    return failures != 0;
}

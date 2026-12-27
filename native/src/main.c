/* Home+ native — a tvOS-style home screen for webOS, drawn with SDL2 + GLES2.
 *
 * Rendered on the GPU by our own GLES2 renderer (render.c): Liquid Glass panels,
 * rounded shapes and text, a few dozen quads a frame. Animations run at the
 * display refresh rate, and when nothing moves the loop sleeps.
 *
 * Data comes from the Home+ service's local API (see service/src/api.c).
 *
 * This file starts it and runs the frame loop: update() advances every animated value, OLED care's
 * stages and the pixel orbit included. The rest is a file per feature; home.h lists them. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <time.h>

#include "home.h"

State S;

void request_data(void)
{
    S.asked_all_at = SDL_GetTicks() | 1;
    if (!S.layout_loaded) net_get_json("/api/layout", TAG_LAYOUT, 0, 0);
    apps_ask();
    rail_request(SRC_STREMIO);
    if (want_source() > SRC_STREMIO) rail_request(want_source());
    net_get_json("/api/system", TAG_SYSTEM, 0, 0);
    net_get_json("/api/home", TAG_HOME, 0, 0);
    net_events(TAG_EVENTS); /* the Settings key, through the service (once) */
    net_get_json("/api/prefs", TAG_PREFS, 0, 0);
    language_ask(); /* (changed while Home+ was away: what it says is made again in that one) */
    /* the Control Center's controls, quietly (1), so their glyphs are made at rest (cc_warm), not as it opens */
    if (!S.cc.n) cc_ask(CC_QUIET);
}

void open_asked(int what)
{
    if (what == OPEN_SETTINGS) open_settings_sheet();
    else if (what == OPEN_RECENTS) sw_open();
    else if (what == OPEN_ACCESSIBILITY) settings_page(PAGE_ACCESS, 0);
    else if (what == OPEN_GENERAL) settings_page(PAGE_GENERAL, 0);
    else if (what == OPEN_ACCOUNTS) settings_page(PAGE_ACCOUNTS, 0);
    else if (what == OPEN_ABOUT) settings_page(PAGE_ABOUT, 0);
    else if (what == OPEN_DESIGN) design_open(S.design_request);
    else if (what == OPEN_UPDATES) updates_open(1);
    else if (what == OPEN_DISPLAY) { /* Wallpaper, asked for over another app: its QR code needs Home+'s own screen, so on that row */
        settings_page(PAGE_DISPLAY, 0);
        for (int i = 0; i < S.sheet.n; i++)
            if (S.sheet.it[i].act == ACT_WALLPAPER) { settings_page(PAGE_DISPLAY, i); break; }
    }
}

/* Advances every animated value once per frame. Drawing only reads them: the
 * scene is drawn twice, into the glass backdrop and then to the screen. */
int update(float dt)
{
    int anim = 0;
    update_clock();
    language_tick();
    updates_tick();
    int row = S.focus / COLS;
    if (S.reduce_motion) S.scrolled = row > 0 ? 1.0f : 0.0f;
    else approach(&S.scrolled, row > 0 ? 1.0f : 0.0f, 10, dt, &anim);
    S.scroll_target = row == 0 ? 0 : 380 - (GRID_TOP + row * ROW_H);
    if (row > 0) {
        /* don't scroll past the point where the last row (and its label) sits at the
         * bottom of the safe area: a short last stretch would otherwise stop mid-screen */
        int rows = (S.nitems + COLS - 1) / COLS;
        float lowest = (H - SAFE_Y) - (GRID_TOP + (rows - 1) * ROW_H + GRID_H + (S.show_names || S.large_text ? 80 : 60));
        if (S.scroll_target < lowest) S.scroll_target = lowest;
    }
    if (S.reduce_motion) S.scroll = S.scroll_target, S.scroll_v = 0;
    else spring(&S.scroll, &S.scroll_v, S.scroll_target, 0.5f, 1.0f, dt, &anim);

    /* the Top Shelf belongs to the last top-row app focused, also while it shows
     * Continue Watching: scrolled below the dock, its picture stays behind, blurred */
    if (S.focus < COLS) S.shelf_cur = S.focus;
    /* the chevron shows while Up from the focused app goes into its Continue Watching */
    int chev = !S.hide_hints && S.zone == ZONE_GRID && S.focus < COLS && rail_active() && !S.ninputs && !S.sheet.open && !S.recents.open && !S.moving;
    approach(&S.chevron_a, chev ? 1.0f : 0.0f, 8, dt, &anim);
    if (rail_active()) {
        Uint32 now = SDL_GetTicks();
        int nx = (S.rail_index + 1) % S.nrail;
        /* it turns every 10 s while its app has focus, nothing covers it and the screen is awake
         * (unless Settings says it stays still) */
        int turning = !S.shelf_still && (S.zone == ZONE_GRID || S.zone == ZONE_INPUTS) && S.nrail > 1 && !S.sheet.open && !S.recents.open && !S.moving &&
                      S.idle_stage == 0;
        if (!turning) S.rail_next = 0;
        else if (!S.rail_next) S.rail_next = (now + ROTATE_MS) | 1;
        else if ((Sint32)(now - S.rail_next) >= 0 && rail_ready(nx)) { /* the next's pictures are in (not merely not loading: let go, they'd be waited for) */
            rail_focus(nx);
            S.rail_next = (now + ROTATE_MS) | 1;
        }
    }
    shelf_load();
    update_page(dt, &anim);
    wall_grid_tick(dt, &anim);
    if (!S.reduce_motion && !S.offscreen && apps_loading()) anim = 1; /* placeholders shimmer */
    if (!S.reduce_motion && !S.offscreen) /* so do tiles while their icons load */
        for (int i = 0; i < S.nitems && !anim; i++) {
            App *a = item_app(i);
            if (a && a->icon_state == 1) anim = 1;
        }
    /* while OK is down the focused thing sinks a little (1.06), then pops back */
    int pressed = S.ok_down && !S.ok_long && !S.sheet.open && !S.recents.open;
    float on = pressed ? 0.6f : 1.0f, resp = pressed ? 0.12f : 0.35f, damp = pressed ? 1.0f : 0.7f;
    for (int i = 0; i < S.nitems; i++) {
        App *a = item_app(i);
        int f = i == S.focus && S.zone == ZONE_GRID;
        spring(a ? &a->s : &S.special_s, a ? &a->sv : &S.special_v, f ? on : 0.0f, f ? resp : 0.35f, f ? damp : 0.7f, dt, &anim);
    }
    inputs_update(dt, &anim, on, resp, damp);
    for (int i = 0; i < TOP_COUNT; i++) {
        int f = S.zone == ZONE_TOP && S.top_index == i && !S.cc.open; /* open, focus is in the Control Center */
        spring(&S.top_s[i], &S.top_v[i], f ? on : 0.0f, f ? resp : 0.35f, f ? damp : 0.7f, dt, &anim);
    }
    /* the Control Center slides in and settles without a bounce, and goes back out quicker (cc.c: cc_in) */
    spring(&S.cc.t, &S.cc.tv, S.cc.open ? 1.0f : 0.0f, S.reduce_motion ? 0.15f : S.cc.open ? 0.42f : 0.3f, 1.0f, dt, &anim);
    if (S.cc.marquee && S.cc.open) anim = 1; /* a long name is scrolling */
    Uint32 tick = SDL_GetTicks();
    int cc_vis = S.cc.open || S.cc.t > 0.004f;
    for (int i = 0; i < S.cc.n; i++) {
        CCItem *c = &S.cc.it[i];
        int f = S.cc.open && S.cc.index == i && !S.cc.list;
        spring(&c->s, &c->sv, f ? on : 0.0f, f ? resp : 0.35f, f ? damp : 0.7f, dt, &anim);
        if (c->shake) {
            if (tick - c->shake < 450) { if (cc_vis) anim = 1; }
            else c->shake = 0;
        }
        if (c->flash) {
            if (tick - c->flash < 1800) { if (cc_vis) anim = 1; }
            else c->flash = 0;
        }
    }
    spring(&S.cc.plus_s, &S.cc.plus_v, S.cc.editing && S.cc.index == S.cc.n ? on : 0.0f, 0.35f, 0.7f, dt, &anim);
    spring(&S.cc.reset_s, &S.cc.reset_v, S.cc.editing && S.cc.index == S.cc.n + 1 ? on : 0.0f, 0.35f, 0.7f, dt, &anim);
    spring(&S.cc.list_t, &S.cc.list_v, S.cc.list ? 1.0f : 0.0f, S.reduce_motion ? 0.15f : 0.3f, 0.9f, dt, &anim);
    if (S.cc.open && S.cc.editing && !S.reduce_motion) anim = 1; /* they wobble */
    if (pressed) anim = 1; /* the hold bar fills */
    if (S.launching) {
        Uint32 held = SDL_GetTicks() - S.launch_at;
        if (held < 2500) anim = 1;
        if (held > 10000) {
            char msg[200];
            App *la = item_app(S.launch_item);
            if (la) text_fmt(msg, sizeof msg, T("%s is taking a while to open"), la->title);
            else text_fmt(msg, sizeof msg, "%s", T("The app is taking a while to open"));
            toast(msg, 3500);
            S.launching = 0;
        }
    }
    if (S.moving && !S.reduce_motion) anim = 1; /* wobble */
    if (S.sheet.open) {
        spring(&S.sheet.t, &S.sheet.tv, 1, 0.42f, 0.82f, dt, &anim);
        int nfoot = sheet_footer(), nlist = S.sheet.n - nfoot, rows = sheet_rows(nfoot);
        if (S.sheet.index < nlist) S.sheet.first = keep_in_view(S.sheet.first, S.sheet.index, rows, nlist, rows > 4);
        if (S.sheet.t < 0.05f) S.sheet.scroll = (float)S.sheet.first; /* opens already in place */
        spring(&S.sheet.scroll, &S.sheet.scroll_v, (float)S.sheet.first, 0.5f, 1.0f, dt, &anim);
    }
    sw_update(dt, &anim);
    if (S.ghost.on) {
        spring(&S.ghost.t, &S.ghost.tv, 0, 0.32f, 1.0f, dt, &anim);
        if (S.ghost.t <= 0.002f) S.ghost.on = 0;
    }
    spring(&S.toast_t, &S.toast_v, toast_on() ? 1.0f : 0.0f, 0.4f, 0.85f, dt, &anim);

    /* when focus lands the element sways for a moment and its highlight follows
     * a moving light (from the pointer if it moved lately), then it settles. The
     * carousel's titles count as focus only while you step through them: the Top
     * Shelf turning by itself moves nothing */
    int layer = S.recents.open ? 2 : S.sheet.open ? 1 : S.cc.open ? 3 : 0; /* home, a sheet, Recents, Control Center */
    int key = layer == 2 ? 2000000 + S.recents.index * 2 + S.recents.close_all
            : layer == 1 ? 1000000 + (S.sheet.split && S.sheet.side ? 1000 + S.sheet.cat : S.sheet.index)
            : layer == 3 ? 3000000 + (S.cc.list ? 1000 + S.cc.list * 100 + S.cc.list_index : S.cc.index)
                         : S.zone * 100000 + S.focus * 1000 + S.top_index * 100 + (S.zone == ZONE_RAIL ? S.rail_index : 0) +
                               (S.zone == ZONE_INPUTS ? S.input_index : 0);
    if (key != S.focus_key) {
        /* a tick when a key moved focus: not when a layer opens or closes, nor
         * when the pointer or a reset moves it */
        if (S.tick_armed && layer == S.focus_key / 1000000) snd_play(focus_tick(), focus_x());
        S.focus_key = key;
        /* only focus landing on the home screen sways it: moving through a sheet, Recents or the Control
         * Center swayed the tile under them, and redrew and blurred the scene behind them for 1.6 s a move */
        if (!layer) S.sway_t = 0;
    }
    anim |= design_tick();
    if (S.pointer_off && (S.ptr_mode || S.cursor_up)) pointer_home();
    S.tick_armed = 0;
    float bx = -0.6f, by = -0.8f;
    if (S.ptr_at && SDL_GetTicks() - S.ptr_at < 3000) {
        bx = S.ptr_x;
        by = S.ptr_y;
    } else if (S.ptr_at) {
        S.ptr_at = 0;
    }
    float amp = 0;
    if (S.reduce_motion) S.sway_t = 1.6f; /* no sway, the light stays put */
    if (S.sway_t < 1.6f) {
        S.sway_t += dt;
        amp = fmaxf(0, 1 - S.sway_t / 1.6f);
        amp *= amp;
        anim = 1;
    }
    float ang = 0.6f * amp * sinf(S.sway_t * 2 * (float)M_PI / 1.1f);
    S.light_x = bx * cosf(ang) - by * sinf(ang);
    S.light_y = bx * sinf(ang) + by * cosf(ang);

    if (S.back_at && SDL_GetTicks() - S.back_at < BACK_MS) anim = 1; /* back from an app, it comes into focus */
    float dim = S.idle_stage >= 1 ? 1.0f : 0.0f, black = S.idle_stage >= 2 ? 1.0f : 0.0f;
    approach(&S.dim, dim, dim > S.dim ? 2.5f : 10.0f, dt, &anim);
    approach(&S.black, black, black > S.black ? 2.5f : 10.0f, dt, &anim);
    return anim;
}

/* How far a frame moves animations on: the whole refreshes since the last frame (up to 0.1 s). With vsync
 * each frame is on screen for whole refreshes however late the loop woke to draw it, so measured time
 * made even motion uneven (the C3's frames came 12 to 23 ms apart at a steady 60 Hz). A refresh is the
 * middle of the last 15 gaps between animating frames: the screen's own, which isn't always the one SDL
 * says (after 50 Hz video the C3's screen stays at 50 Hz and SDL still says 60), or the pace frames come at.
 * After a rest it's one: the time the loop slept isn't motion (it was 100 ms, a jump at the start of every
 * animation). */
static float frame_dt(int resting)
{
    enum { N = 15 };
    static Uint64 last;
    static double tick, refresh, gaps[N];
    static int next;
    if (!tick) {
        SDL_DisplayMode m;
        tick = 1.0 / (double)SDL_GetPerformanceFrequency();
        refresh = SDL_GetCurrentDisplayMode(0, &m) == 0 && m.refresh_rate >= 24 ? 1.0 / m.refresh_rate : 1 / 60.0;
        for (int i = 0; i < N; i++) gaps[i] = refresh;
    }
    Uint64 now = SDL_GetPerformanceCounter();
    double gap = (now - last) * tick, n = 1;
    if (!resting && last) {
        double s[N];
        gaps[next] = gap;
        next = (next + 1) % N;
        for (int i = 0; i < N; i++) { /* sorted, for the middle one: an odd long or short gap doesn't move it */
            int j = i;
            for (; j > 0 && s[j - 1] > gaps[i]; j--) s[j] = s[j - 1];
            s[j] = gaps[i];
        }
        refresh = s[N / 2];
        if (refresh < 1.0 / 240.0) refresh = 1.0 / 240.0;
        else if (refresh > 0.1) refresh = 0.1;
        n = floor(gap / refresh + 0.5);
    }
    last = now;
    double dt = refresh * (n < 1 ? 1 : n);
    return (float)(dt > 0.1 ? 0.1 : dt);
}

/* ------------------------------------------------------------------ setup */

static int load_assets(void)
{
    char *base = SDL_GetBasePath();
    char path[1024];
    lang_start(base ? base : "./"); /* the language the service last said, before the first text is made */
    font_prefer_tc(!strcmp(lang_tag(), "zh-Hant"));
    snprintf(path, sizeof path, "%sassets/fonts/Inter-Medium.ttf", base ? base : "./");
    S.f_medium = font_load(path);
    snprintf(path, sizeof path, "%sassets/fonts/Inter-SemiBold.ttf", base ? base : "./");
    S.f_semi = font_load(path);
    snprintf(path, sizeof path, "%sassets/fonts/Inter-Bold.ttf", base ? base : "./");
    S.f_bold = font_load(path);
    SDL_free(base);
    if (!S.f_medium || !S.f_semi || !S.f_bold) {
        fprintf(stderr, "homeplus: fonts missing\n");
        return 0;
    }
    home_texts();
    S.top_tex[TOP_SETTINGS] = gfx_icon(ICON_CONTROLS, 64); /* the Control Center's glyph: drawn at 30 px, 64 stays sharp */
    S.cc.picked = S.cc.ran = -1; /* the controls come from the service (their glyphs are made when first drawn) */
    S.chevron = gfx_icon(ICON_CHEVRON, 64);
    S.top_w[TOP_SETTINGS] = S.top_h[TOP_SETTINGS] = 30;
    return 1;
}

/* What's made ahead, so it isn't made when it's wanted: one thing at a time, while nothing moves and nothing waits, as
 * some take 20 ms on the C3. 0: there's nothing left */
static int chore(void)
{
    if (r_warm()) return 1;
    return S.nitems && (cc_warm() || settings_warm() || snd_warm()); /* (once the apps are there) */
}

/* A big picture on its way to the GPU while something moves, a few strips a frame: 1920 x 1080 takes 2.5 to 8.5 ms on
 * the C3, and 35 the first time. The answers after it needn't wait. */
static struct {
    Result r; /* (r.rgba: there is one) */
    Tex *tex;
    int rows;
} upload;

/* As much of it as there's time for (0: all of it). Whole, it's an answer as any other. */
static int upload_part(Uint64 until)
{
    Uint64 t0 = perf_clock();
    int tag = upload.r.tag, changed = 0;
    do upload.tex = r_tex_part(upload.tex, upload.r.rgba, upload.r.w, upload.r.h, &upload.rows);
    while (upload.rows < upload.r.h && (!until || SDL_GetPerformanceCounter() < until));
    if (upload.rows == upload.r.h) {
        upload.r.tex = upload.tex;
        changed = handle_result(&upload.r);
        upload.tex = upload.r.tex; /* (not wanted any more) */
        r_tex_free(&upload.tex);
        net_result_free(&upload.r);
        memset(&upload, 0, sizeof upload);
    }
    perf_answer(tag, t0);
    return changed;
}

/* Another app is in front. A picture half way there is finished first, so it's let go with the others. */
static void leave(void)
{
    if (upload.r.rgba) upload_part(0);
    go_offscreen();
}

int main(int argc, char **argv)
{
    (void)argc;
    (void)argv;
    Uint64 t0 = SDL_GetPerformanceCounter();
#define SINCE() ((SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency())
    /* LG's SDL: let the app handle Back/Exit itself instead of the system closing it. */
    SDL_SetHint("SDL_WEBOS_ACCESS_POLICY_KEYS_BACK", "true");
    SDL_SetHint("SDL_WEBOS_ACCESS_POLICY_KEYS_EXIT", "true");
    SDL_SetHint("SDL_WEBOS_CURSOR_SLEEP_TIME", "5000");

    if (SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS) != 0) {
        fprintf(stderr, "homeplus: SDL_Init: %s\n", SDL_GetError());
        return 1;
    }
    double sdl_ms = SINCE();
    /* the service is asked at once: its answers wait for the first frame, not the other way round */
    S.shelf_cur = S.page_app = S.prev_app = S.want_app = -1;
    S.home_trial_available = 1;
    S.page_rail = S.prev_rail = S.want_rail = -2;
    S.feat_req = -1;
    S.shelf_details = SHELF_DETAILS_FULL;
    S.inputs_off = 1; /* the inputs' row is off until Settings turns it on (prefs inputsRow) */
    S.orbit_k = -1;
    snd_driver();
    net_prepare(TAG_ICON, prepare_icon); /* icons become tiles on the workers, not between frames */
    net_start();
    setup_check(); /* loads the data once the service is up and elevated */

    r_gl_attributes();
    S.win = SDL_CreateWindow("Home+", SDL_WINDOWPOS_UNDEFINED, SDL_WINDOWPOS_UNDEFINED, W, H,
                             SDL_WINDOW_OPENGL | (getenv("HOMEPLUS_SCREENSHOT") ? 0 : SDL_WINDOW_FULLSCREEN_DESKTOP) | SDL_WINDOW_SHOWN);
    if (!S.win) {
        fprintf(stderr, "homeplus: window: %s\n", SDL_GetError());
        return 1;
    }
    if (!r_init(S.win, W, H)) {
        fprintf(stderr, "homeplus: renderer init failed\n");
        return 1;
    }
    double drawing_ms = SINCE();
    if (!load_assets()) return 1;
    perf_check();
    pointer_home();
    start_idle_wait();
    {
        int dw, dh, ww, wh;
        SDL_GL_GetDrawableSize(S.win, &dw, &dh);
        SDL_GetWindowSize(S.win, &ww, &wh);
        log_remote("native up: renderer=gles2 drawable=%dx%d window=%dx%d idle=%s; in %.0f ms (SDL %.0f, a window to draw in %.0f)",
                   dw, dh, ww, wh, S.wl_fd >= 0 ? "poll" : "sdl", SINCE(), sdl_ms, drawing_ms);
    }
    S.last_input = SDL_GetTicks();

    const char *shot = getenv("HOMEPLUS_SCREENSHOT"); /* host preview: render then save a PNG */
    /* tests: run as on the TV for this long, then say how often the loop woke and drew in its last 10 s,
     * and how much of that time went on drawing (all of it while it never stops, at any frame rate) */
    Uint32 rest_ms = getenv("HOMEPLUS_REST_REPORT_MS") ? (Uint32)atoi(getenv("HOMEPLUS_REST_REPORT_MS")) : 0;
    unsigned rest_wakes = 0, rest_frames = 0, rest_drawing_ms = 0;
    Uint32 shot_at = shot ? SDL_GetTicks() + (Uint32)atoi(getenv("HOMEPLUS_SCREENSHOT_MS") ? getenv("HOMEPLUS_SCREENSHOT_MS") : "2500") : 0;
    extern void homeplus_preview_input(Uint32 elapsed);

    int running = 1, animating = 1, drew = 1, answers = 0, chores = 0, apps_up = 0;
    Uint32 last = SDL_GetTicks(), start = last;
    while (running) {
        SDL_Event e;
        /* sleep while idle or hidden; wake on input, a queued event or what's due next */
        int got;
        if (shot || ((animating || chores) && !S.offscreen) || answers) got = SDL_PollEvent(&e);
        else if ((Sint32)(S.keys_until - SDL_GetTicks()) > 0) got = SDL_WaitEventTimeout(&e, 10);
        else got = wait_event(&e, next_wake_ms(), drew);
        drew = 0;
        int dirty = 0;
        while (got) {
            dirty |= e.type != net_event; /* (the service's answers redraw only what they change) */
            switch (e.type) {
            case SDL_QUIT: running = 0; break;
            case SDL_KEYDOWN:
                if (e.key.keysym.sym == WEBOS_KEY_CURSOR_HIDE) { /* the pointer fell asleep: not input */
                    keys_take_over();
                    S.cursor_up = 0;
                    break;
                }
                S.keys_until = SDL_GetTicks() + 600;
                perf_key(e.key.timestamp);
                if (wake(1)) break;
                on_key_down(&e.key);
                break;
            case SDL_KEYUP:
                if (S.swallow_up) {
                    S.swallow_up = 0;
                    break;
                }
                on_key_up(&e.key);
                break;
            case SDL_MOUSEMOTION:
                /* the Magic Remote pointer: what it points at gets focus */
                if (S.pointer_off || wake(0)) break;
                {
                    int mx = e.motion.x, my = e.motion.y;
                    to_logical(&mx, &my);
                    if (pointer_moved(mx, my) && !S.moving && !S.ok_down) pointer_at(mx, my, 1);
                }
                break;
            case SDL_MOUSEBUTTONDOWN:
                if (wake(0)) { S.ptr_press = 0; break; }
                if (e.button.button == SDL_BUTTON_LEFT && !S.ok_down) {
                    int mx = e.button.x, my = e.button.y, outside = 0;
                    to_logical(&mx, &my);
                    S.click_x = mx;
                    if (!pointer_click(mx, my)) { /* the keys are in charge: it's their OK */
                        S.click_x = -1;
                        S.ptr_press = 1;
                        S.ptr_dismiss = 0;
                        S.ok_down = SDL_GetTicks();
                        S.ok_long = 0;
                        break;
                    }
                    S.ptr_press = pointer_at(mx, my, 1);
                    /* a click beside a sheet closes it, as Back would */
                    S.ptr_dismiss = !S.ptr_press && S.sheet.open && !S.sheet.locked && !S.recents.open &&
                                    design_hit(mx, my, 0) < 0 && (sheet_button_at(mx, my, &outside), outside);
                    if (!S.ptr_press && S.cc.open && !S.sheet.open) S.ptr_dismiss = 1; /* and beside the Control Center */
                    if (S.ptr_press) { /* held, it opens options like a held OK */
                        S.ok_down = SDL_GetTicks();
                        S.ok_long = 0;
                    }
                }
                break;
            case SDL_MOUSEBUTTONUP:
                if (e.button.button != SDL_BUTTON_LEFT) break;
                if (S.ptr_press && S.ok_down) ok_release();
                else if (S.ptr_dismiss && S.sheet.open) {
                    if (S.sheet.page == PAGE_UPDATES) updates_keep();
                    else if (S.sheet.page == PAGE_LANGUAGE_OFFER) language_offer_answer(0);
                    else if (S.welcome_access || S.sheet.parent == PAGE_WELCOME) welcome_page(S.welcome_access ? 2 : 3);
                    else sheet_dismiss();
                }
                else if (S.ptr_dismiss && S.cc.open) cc_close();
                S.ptr_press = S.ptr_dismiss = 0;
                break;
            case SDL_MOUSEWHEEL:
                if (wake(0)) break;
                if (S.recents.open) sw_key(e.wheel.y < 0 ? SDLK_RIGHT : SDLK_LEFT);
                else if (S.sheet.open && design_key(e.wheel.y < 0 ? SDLK_DOWN : SDLK_UP)) break;
                else if (S.sheet.open && S.sheet.split && (S.sheet.side || (S.ptr_mode && S.sheet.px + SIDE_W > 0))) {
                    int mx = 0, my = 0;
                    SDL_GetMouseState(&mx, &my);
                    to_logical(&mx, &my);
                    if (S.sheet.side || (mx >= S.sheet.px && mx < S.sheet.px + SIDE_W)) {
                        int next = S.sheet.cat + (e.wheel.y < 0 ? 1 : -1);
                        if (next >= 0 && next < S.sheet.ncat) settings_page(PAGE_MAIN, next);
                    } else {
                        if (e.wheel.y < 0 && S.sheet.index < S.sheet.n - 1) S.sheet.index++;
                        else if (e.wheel.y > 0 && S.sheet.index > 0) S.sheet.index--;
                    }
                }
                else if (S.sheet.open) {
                    if (e.wheel.y < 0 && S.sheet.index < S.sheet.n - 1) S.sheet.index++;
                    else if (e.wheel.y > 0 && S.sheet.index > 0) S.sheet.index--;
                } else if (S.cc.open) {
                    if (S.cc.list) cc_list_key(e.wheel.y < 0 ? SDLK_DOWN : SDLK_UP);
                    else cc_move(0, e.wheel.y < 0 ? 1 : -1);
                } else move_focus(0, e.wheel.y < 0 ? 1 : -1);
                break;
            case SDL_APP_DIDENTERBACKGROUND:
                perf_window(&e);
                leave();
                break;
            case SDL_APP_DIDENTERFOREGROUND:
                perf_window(&e);
                come_back();
                break;
            case SDL_WINDOWEVENT:
                perf_window(&e);
                if (e.window.event == SDL_WINDOWEVENT_FOCUS_GAINED || e.window.event == SDL_WINDOWEVENT_SHOWN ||
                    e.window.event == SDL_WINDOWEVENT_RESTORED)
                    come_back();
                else if (e.window.event == SDL_WINDOWEVENT_HIDDEN || e.window.event == SDL_WINDOWEVENT_MINIMIZED)
                    leave();
                break;
            default:
                if (e.type == net_event) answers = 1;
            }
            got = SDL_PollEvent(&e);
        }
        /* the service's answers: all of them at rest; while animating 2 ms' worth a frame, the rest on the next */
        if (answers) {
            Uint64 until = animating && !shot ? SDL_GetPerformanceCounter() + SDL_GetPerformanceFrequency() / 500 : 0;
            Result r;
            while ((answers = net_poll(&r, !upload.r.rgba))) {
                if (until && NET_BIG(&r)) {
                    upload.r = r;
                    continue;
                }
                Uint64 t1 = perf_clock();
                dirty |= handle_result(&r);
                perf_answer(r.tag, t1);
                net_result_free(&r);
                if (until && SDL_GetPerformanceCounter() >= until) break;
            }
            if (upload.r.rgba) {
                dirty |= upload_part(until);
                answers = 1; /* (what's left of it, or another that was passed over) */
            }
            if (S.offscreen && S.away) ready_home(); /* what it comes back to may be in */
            chores = 1; /* (the Control Center's list, say) */
        }

        Uint32 now = SDL_GetTicks();
        if (rest_ms && (rest_ms <= 10000 || now - start >= rest_ms - 10000)) rest_wakes++;
        if (rest_ms && now - start >= rest_ms) {
            printf("at rest: %.1f wakes/s, %.1f frames/s, drawing %u%% of the time\n", rest_wakes / 10.0, rest_frames / 10.0,
                   rest_drawing_ms / 100);
            fflush(stdout);
            running = 0;
        }
        snd_idle();
        hidden_idle(now);
        if (S.ok_down && !S.ok_long && now - S.ok_down >= (Uint32)HOLD_MS) {
            S.ok_long = 1;
            if (!S.sheet.open && !S.recents.open && !S.moving && S.zone == 0) {
                snd_play(SND_SELECT, focus_x());
                open_app_sheet();
            } else if (S.cc.open && !S.sheet.open) {
                snd_play(SND_SELECT, focus_x());
                cc_long_press();
            } else if (!S.sheet.open && !S.recents.open && S.zone == ZONE_RAIL && (S.rail_source == SRC_JELLYFIN ||
                       (S.rail_source == SRC_STREMIO && is_stremio_origin(item_app(S.focus))))) {
                snd_play(SND_SELECT, focus_x());
                open_card_sheet();
            }
            dirty = 1;
        }
        signin_poll(now);
        if (S.setup_retry && (Sint32)(now - S.setup_retry) >= 0) {
            S.setup_retry = 0;
            net_wake_service(TAG_WAKE);
            setup_check();
        }
        if (S.next_retry && (Sint32)(now - S.next_retry) >= 0) {
            S.next_retry = 0;
            apps_ask();
            rail_request(SRC_STREMIO);
            if (!S.layout_loaded) net_get_json("/api/layout", TAG_LAYOUT, 0, 0);
        }
        if (shot || rest_ms) homeplus_preview_input(now - start);
        if (S.toast_tex) { /* redraw only while fading in or out, not at 60 fps while it sits still */
            if (toast_on()) {
                if (S.toast_t < 0.999f) dirty = 1;
            } else if (S.toast_t > 0.004f) {
                dirty = 1;
            } else {
                tex_free(&S.toast_tex);
            }
        }
        {
            static time_t last_clock_min = -1;
            time_t tt = time(NULL), epoch_min = tt / 60;
            if (epoch_min != last_clock_min || S.clock_min < 0) {
                last_clock_min = epoch_min;
                struct tm lt;
                if (localtime_r(&tt, &lt) && lt.tm_hour * 60 + lt.tm_min != S.clock_min) dirty = 1;
            }
        }
        /* OLED: idle stages, and a 1 px step of the pixel orbit every minute (within +-4 px) */
        {
            Uint32 idle = now - S.last_input;
            Uint32 dim_ms = S.idle_dim_ms ? S.idle_dim_ms : IDLE_DIM_MS, off_ms = S.idle_off_ms ? S.idle_off_ms : IDLE_OFF_MS;
            int stage = off_ms != IDLE_NEVER && idle >= off_ms ? 2 : dim_ms != IDLE_NEVER && idle >= dim_ms ? 1 : 0;
            if (stage != S.idle_stage && !shot) {
                S.idle_stage = stage;
                dirty = 1;
            }
            int k = (int)(now / 60000);
            if (k != S.orbit_k) {
                S.orbit_k = k;
                int still = shot || S.orbit_off; /* Settings -> Display & OLED -> Pixel Shift */
                r_set_offset(still ? 0 : roundf(4 * sinf(k * 0.61f)), still ? 0 : roundf(4 * sinf(k * 0.37f + 1.0f)));
                if (!still) dirty = 1;
            }
        }
        /* woken for what a frame does (the Top Shelf turning, its next page): draw one */
        if (!dirty && !animating && next_wake_ms() == 0) dirty = 1;
        /* nothing to draw while hidden behind another app or once the screen is black (in a screenshot's run too,
         * which draws every frame, while hidden: the preview's X) */
        if (S.offscreen || (S.idle_stage == 2 && S.black >= 0.999f && !shot)) dirty = animating = 0;

        if (dirty || animating || (shot && !S.offscreen)) {
            /* (screenshots are taken at a time: there it's the time that went by) */
            float dt = shot ? fminf((now - last) / 1000.0f, 0.1f) : frame_dt(!animating);
            if (S.settle) dt = 2, S.settle = 0; /* (springs and fades end well within 2 s) */
            int take = shot && (Sint32)(now - shot_at) >= 0;
            animating = render(dt, take ? shot : NULL);
            if (!animating) { /* at rest */
                perf_rest();
                chores = shot ? chore() : 1;
            }
            if (S.nitems && !apps_up) {
                double ms;
                int n = r_programs(&ms);
                apps_up = 1;
                log_remote("native: the apps on screen %.0f ms after the start (%d shader programs made in %.0f)", SINCE(), n, ms);
            }
            drew = 1;
            S.drawn_at = now;
            if (rest_ms && (rest_ms <= 10000 || now - start >= rest_ms - 10000)) rest_frames++, rest_drawing_ms += SDL_GetTicks() - now;
            if (take) running = 0;
        } else if (chores && !answers && !S.offscreen) {
            chores = chore();
        }
        if (!animating && !chores && !answers) rest_tell();
        last = now;
    }
    perf_rest();
    net_stop();
    r_shutdown();
    SDL_Quit();
    return 0;
}

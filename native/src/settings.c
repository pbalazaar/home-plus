/* Home+ native: Settings, like tvOS's: its pages listed on the left, the one on show on the right. */
#include <math.h>
#include <stdio.h>
#include <string.h>

#include "home.h"

/* ---- Settings: each row shows its current value under its name's line on what it does; OK or Left
 * and Right change it, › opens another sheet, and Back goes back to the list of pages. */

#define SWATCH_PITCH 50

/* The room a row leaves its name and the line under it: its width, less its margins, what draw_row puts on its right
 * (its value and arrows, a tick, the colours) and a gap. A Settings page's rows step with Left and Right (stepper). */
static int row_room(const SheetItem *it, int stepper)
{
    static int arrow, tick;
    if (!arrow) arrow = text_width(S.f_semi, 34, "\xE2\x80\xBA"), tick = text_width(S.f_medium, SHEET_BUTTON_PX, "\xE2\x9C\x93");
    int w = S.sheet.split ? SPLIT_W - SIDE_W - 2 * PAD : (S.sheet.wide ? 900 : SHEET_W) - 2 * PAD, right = 0;
    if (it->swatches) {
        right = SWATCH_D + (NTINTS - 1) * SWATCH_PITCH + 6; /* (the ring round the one that's on) */
    } else if (it->check) {
        right = tick;
    } else {
        if (stepper && it->val) right = 2 * arrow + 32;
        else if (it->chevron) right = arrow + (it->val ? 14 : 0);
        if (it->val) right += it->vw;
    }
    return w - (S.sheet.split && COMPACT_ROWS ? 56 : 0) - 2 * 36 - (right ? right + 24 : 0);
}

void settings_row(const char *label, const char *value, Action act, int arg, int chevron, int destructive)
{
    if (S.sheet.n >= MAX_SHEET) return;
    SheetItem row = { 0 }; /* (its value first: its name has the room that leaves) */
    row.chevron = chevron;
    if (value && *value) row.val = text_render(S.f_medium, ROW_PX, value, S.large_text ? 470 : 380, &row.vw, &row.vh);
    int room = row_room(&row, settings_steps(act));
    sheet_add_w(label, act, arg, destructive, S.large_text || room < 600 ? room : 600);
    SheetItem *it = &S.sheet.it[S.sheet.n - 1];
    if (value && *value) text_fmt(it->spoken, sizeof it->spoken, "%s, %s", label, value);
    it->chevron = chevron;
    it->val = row.val, it->vw = row.vw, it->vh = row.vh;
}

static const char *minutes(Uint32 ms, Uint32 dflt, char *buf, size_t cap)
{
    if (ms == IDLE_NEVER) return T("Never");
    text_fmt(buf, cap, T("%d min"), (int)((ms ? ms : dflt) / 60000));
    return buf;
}

/* Settings' pages, in the list on the left: each with its glyph and a line on what's in it */
static const struct { int page; const char *name, *about; int icon; } CATS[] = {
    { PAGE_HOME, TN("Remote & Startup"), TN("Choose what your buttons open and how your TV starts."), ICON_REMOTE },
    { PAGE_DISPLAY, TN("Display & OLED"), TN("Looking after the screen while Home+ is on it."), ICON_BRIGHTNESS },
    { PAGE_ICONS, TN("App Tiles"), TN("How every app\xE2\x80\x99s tile looks."), ICON_TILES },
    { PAGE_CC, TN("Control Center"), TN("The Control Center over other apps."), ICON_CONTROLS },
    { PAGE_GENERAL, TN("General"), TN("Sounds, the clock and hidden apps."), ICON_SETTINGS },
    { PAGE_ACCESS, TN("Accessibility"), TN("Pick a preset or adjust each setting yourself."), ICON_ACCESS },
    { PAGE_ACCOUNTS, TN("Accounts"), TN("Continue Watching, and what\xE2\x80\x99s popular on your apps."), ICON_PERSON },
    { PAGE_TV, TN("TV Settings"), TN("LG\xE2\x80\x99s own settings."), ICON_TV },
    { PAGE_ABOUT, TN("About"), TN("Home+ itself, and removing it."), ICON_INFO },
};
#define NCATS ((int)(sizeof CATS / sizeof CATS[0]))

/* ...and a glyph Settings opens with (1; 0: they're all made): the sidebar's, and those of its first page's rows */
int settings_warm(void)
{
    static const int ROWS[] = { ICON_HOME, ICON_SETTINGS, ICON_INPUT, ICON_POWER, ICON_REMOTE, ICON_SLIDERS };
    for (int i = 0; i < NCATS + (int)(sizeof ROWS / sizeof *ROWS); i++) {
        int icon = i < NCATS ? CATS[i].icon : ROWS[i - NCATS];
        if (!S.cc.glyph[icon]) return cc_glyph(icon, 0) != NULL;
    }
    return 0;
}

/* the pages this TV has a use for */
static int cat_shown(int page)
{
    if (page == PAGE_CC) return S.settings_key_available && S.piccap; /* over other apps, with PicCap: Blur Over Video */
    if (page == PAGE_TV) return S.nsettings > 0;
    return 1;
}

const char *category_name(int c)
{
    for (int i = 0; i < NCATS; i++) if (CATS[i].page == S.sheet.cat_page[c]) return T(CATS[i].name);
    return "";
}

static void cats_build(void)
{
    S.sheet.ncat = 0;
    for (int i = 0; i < NCATS && S.sheet.ncat < MAX_CATS; i++) {
        if (!cat_shown(CATS[i].page)) continue;
        int c = S.sheet.ncat++;
        S.sheet.cat_page[c] = CATS[i].page;
        S.sheet.cat_icon[c] = CATS[i].icon;
        S.sheet.cat_tex[c] = text_render(S.f_medium, S.large_text ? 35 : 29, T(CATS[i].name), SIDE_W - PAD - PAD / 2 - 76 - 14, &S.sheet.cat_w[c], &S.sheet.cat_h[c]);
    }
}

/* where a page is in the list on the left (-1: not one of them) */
static int cat_of(int page)
{
    for (int c = 0; c < S.sheet.ncat; c++)
        if (S.sheet.cat_page[c] == page) return c;
    return -1;
}

/* Settings rows Left and Right change in place: a switch either way, a choice of times one step along */
int settings_steps(Action act)
{
    switch (act) {
    case ACT_HOME_TOGGLE: case ACT_HOME_MODE: case ACT_DEFAULT_HOME: case ACT_STARTUP: case ACT_SETTINGS_KEY: case ACT_INPUT_KEY:
    case ACT_DIM: case ACT_OFF: case ACT_ORBIT: case ACT_CALM: case ACT_SHELF: case ACT_SHELF_DETAILS: case ACT_WALL_EVERY: case ACT_ARTLESS:
    case ACT_UPDATE_AUTO: case ACT_SOUNDS: case ACT_CLOCK: case ACT_REDUCE_MOTION: case ACT_REDUCE_TRANSPARENCY: case ACT_CC_BLUR_VIDEO:
    case ACT_ACCESS_STEP: case ACT_INPUTS_ROW: case ACT_PERSON_CHOICE:
        return 1;
    default:
        return 0;
    }
}

/* a line on what the last row does, under its name (Extra Large drops descriptions so rows stay readable) */
static void settings_desc(const char *text)
{
    if (!S.sheet.n || S.large_text > 1) return;
    SheetItem *it = &S.sheet.it[S.sheet.n - 1];
    int room = row_room(it, S.sheet.split && settings_steps(it->act));
    tex_free(&it->desc);
    it->desc = text_render(S.f_medium, SPLIT_DESC_PX, text, room < 760 ? room : 760, &it->dw, &it->dh);
}

static void row(const char *label, const char *value, Action act, int arg, int chevron, const char *desc)
{
    settings_row(label, value, act, arg, chevron, 0);
    if (desc) settings_desc(desc);
}

void settings_line(const char *label, const char *value, Action act, int arg, int chevron, const char *desc)
{
    row(label, value, act, arg, chevron, desc);
}

/* an account's row: until the service has said who's signed in, "…", and OK does nothing */
static void account_row(const char *name, const char *value, Action act, int arg, const char *desc)
{
    row(name, S.accounts_known ? value : "\xE2\x80\xA6", S.accounts_known ? act : ACT_NONE, arg, 0, desc);
}

/* Settings: its pages on the left, the one on show on the right. PAGE_MAIN is the list itself, with
 * focus on page index (shown on the right); any other page has focus on its row index. */
void settings_page(int page, int index)
{
    if (page == PAGE_PEOPLE || page == PAGE_PERSON) { people_page(page, index); return; }
    if (page >= PAGE_GUIDE) { design_page(page, index); return; }
    if (page == PAGE_WELCOME) { /* the welcome steps (setup.c): their choices are Settings' own */
        welcome_page(index);
        return;
    }
    if (page == PAGE_LANGUAGES) { /* Back from Report a Wrong Line returns to the Language list */
        language_list();
        S.sheet.parent = PAGE_GENERAL;
        S.sheet.parent_index = index;
        return;
    }
    char v[96], v2[96];
    int home_on = S.home_mode[0] && strcmp(S.home_mode, "off"), chooser = !strcmp(S.home_mode, "chooser");
    sheet_open(T("Settings"));
    S.sheet.split = 1; /* (before its rows: their room is a page's, row_room) */
    cats_build();
    int side = cat_of(page) < 0, cat = side ? index : cat_of(page);
    if (cat < 0 || cat >= S.sheet.ncat) cat = 0;
    page = S.sheet.cat_page[cat];
    S.sheet.cat = cat;
    S.sheet.px = (W - SPLIT_W) / 2;
    S.sheet.py = (H - SPLIT_H) / 2;
    if (side) index = 0;
    int languages = S.nlanguages > 1; /* (English and another: General has a Language row) */
    for (int i = 0; i < NCATS; i++) {
        if (CATS[i].page != page) continue;
        const char *about = page == PAGE_GENERAL && languages ? T("Language, sounds, the clock and hidden apps.") : T(CATS[i].about);
        if (page == PAGE_ACCESS && S.preset && S.preset != 4) {
            text_fmt(v2, sizeof v2, T("%s is on."), preset_name(S.preset));
            about = v2;
        }
        S.sheet.ptitle = text_render(S.f_semi, S.large_text ? 52 : 44, T(CATS[i].name), 900, &S.sheet.ptw, &S.sheet.pth);
        S.sheet.psub = text_render(S.f_medium, S.large_text ? 32 : SHEET_BODY_PX, about, SPLIT_W - SIDE_W - 2 * PAD, &S.sheet.psw, &S.sheet.psh);
    }
    switch (page) {
    case PAGE_HOME:
        if (chooser) {
            row(T("Home Button"), "Home Chooser", ACT_HOME_CHOOSER, 0, 1, T("Home Chooser manages this button."));
        } else {
            row(T("Home Button"), home_on ? "Home+" : T("LG Home"), ACT_DESIGN, PAGE_HOME_CHOICE, 1,
                home_on ? T("Home+ also opens when you close an app.") : T("Open Home+ from your apps."));
            row(T("Open Home+ at Startup"), S.startup_enabled ? T("On") : T("Off"), ACT_STARTUP, 0, 0, NULL);
            S.sheet.it[S.sheet.n - 1].symbol = cc_glyph(ICON_POWER, 0);
        }
        S.sheet.it[0].symbol = cc_glyph(ICON_HOME, 0);
        row(T("Settings Button"), S.settings_key ? T("Control Center") : T("LG Quick Settings"),
            S.settings_key_available ? ACT_SETTINGS_KEY : ACT_DESIGN, PAGE_ADVANCED, !S.settings_key_available, NULL);
        S.sheet.it[S.sheet.n - 1].symbol = cc_glyph(ICON_SETTINGS, 0);
        row(T("Input Button"), S.input_key ? T("Home+ Inputs") : T("LG Input Picker"),
            S.settings_key_available ? ACT_INPUT_KEY : ACT_DESIGN, PAGE_ADVANCED, !S.settings_key_available, NULL);
        S.sheet.it[S.sheet.n - 1].symbol = cc_glyph(ICON_INPUT, 0);
        row(T("Learn Your Remote"), "", ACT_DESIGN, PAGE_GUIDE, 1, NULL);
        S.sheet.it[S.sheet.n - 1].symbol = cc_glyph(ICON_REMOTE, 0);
        row(T("Advanced Settings"), "", ACT_DESIGN, PAGE_ADVANCED, 1, NULL);
        S.sheet.it[S.sheet.n - 1].symbol = cc_glyph(ICON_SLIDERS, 0);
        break;
    case PAGE_DISPLAY:
        row(T("Dim After"), minutes(S.idle_dim_ms, IDLE_DIM_MS, v, sizeof v), ACT_DIM, 0, 0,
            T("With no key pressed, all but the focused tile dims."));
        row(T("Turn Off After"), minutes(S.idle_off_ms, IDLE_OFF_MS, v2, sizeof v2), ACT_OFF, 0, 0,
            T("Then the screen fades to black. A key wakes it."));
        row(T("Pixel Shift"), S.orbit_off ? T("Off") : T("On"), ACT_ORBIT, 0, 0, T("The picture moves a pixel every minute."));
        row(T("Calm Colours"), S.vivid_covers ? T("Off") : T("On"), ACT_CALM, 0, 0, T("Dark app backgrounds, so ambient lights stay calm."));
        row(T("Top Shelf"), S.shelf_still ? T("Stays Still") : T("Turns Pages"), ACT_SHELF, 0, 0,
            T("A new title every 10 seconds, or only when you ask."));
        row(T("Top Shelf Details"), S.shelf_details == SHELF_DETAILS_OFF ? T("Off") :
            S.shelf_details == SHELF_DETAILS_COMPACT ? T("Compact") : T("Full"), ACT_SHELF_DETAILS, 0, 0,
            T("Off: open hint. Compact: genre and rating. Full: synopsis."));
        /* a picture of your own, sent from a phone, or an album's, one after another (wallpaper.c); with one and a TMDB
         * key, which of the two an app with no artwork shows */
        row(T("Wallpaper"), S.wall_path[0] ? T("On") : T("Off"), ACT_WALLPAPER, 0, 1,
            T("Your own picture, behind your apps."));
        if (S.wall_from_album) row(T("New Picture"), wall_every(), ACT_WALL_EVERY, 0, 0, T("Another photo from your Immich album."));
        if (S.wall_path[0] && S.tmdb_configured)
            row(T("Apps Without Artwork"), S.artless_trending ? T("Trending Now") : T("Wallpaper"), ACT_ARTLESS, 0, 0,
                T("Your wallpaper, or what\xE2\x80\x99s trending now from TMDB."));
        static const char *const modes[] = { TN("Off"), TN("Row"), TN("Tiles"), TN("Both") };
        static const char *const descriptions[] = { TN("No inputs row or extra input tiles."),
            TN("Show Live TV and connected inputs above your apps."),
            TN("Put Live TV and HDMI inputs in the app grid."),
            TN("Show the inputs row and add input tiles to the grid.") };
        int mode = !S.inputs_off + 2 * S.inputs_grid;
        row(T("Inputs"), T(modes[mode]), ACT_INPUTS_ROW, 0, 0, T(descriptions[mode]));
        break;
    case PAGE_ICONS: {
        static const char *const about[] = { TN("Each app\xE2\x80\x99s own colours."), TN("Each logo on a dark tile."),
                                             TN("Frosted glass, with white logos."), TN("Glass in a colour, with the logo in a pale tint of it.") };
        for (int l = LOOK_DEFAULT; l <= LOOK_TINTED; l++) {
            sheet_add(T(LOOK_NAME[l]), ACT_ICON_LOOK, l, 0);
            S.sheet.it[S.sheet.n - 1].check = S.icon_look == l;
            settings_desc(T(about[l]));
        }
        if (S.icon_look == LOOK_TINTED) {
            SheetItem row = { 0 };
            row.swatches = 1; /* (its name in the room the colours leave) */
            sheet_add_w(T(TINTS[S.icon_tint].name), ACT_ICON_TINT, 0, 0, row_room(&row, 0));
            S.sheet.it[S.sheet.n - 1].swatches = 1;
            settings_desc(T("Left and Right pick another colour."));
        }
        break;
    }
    case PAGE_CC:
        row(T("Blur Over Video"), S.cc_blur_video ? T("On") : T("Off"), ACT_CC_BLUR_VIDEO, 0, 0,
            T("Pauses PicCap while the Control Center is open."));
        sheet_body(T("Over other apps, the Control Center\xE2\x80\x99s glass blurs what\xE2\x80\x99s behind it.\n"
                     "The TV captures video for one app at a time, and PicCap has it:\n"
                     "Blur Over Video pauses PicCap while the Control Center is open,\n"
                     "so its glass can blur the video too."));
        break;
    case PAGE_GENERAL:
        if (languages) { /* Automatic and what it gives, or the one picked: OK opens the list (language.c) */
            char now[256];
            int automatic = !strcmp(S.language_picked, "auto") || !S.language_picked[0];
            text_fmt(now, sizeof now, T("Follows the TV\xE2\x80\x99s language. Now: %s."), language_name(lang_tag()));
            row(T("Language"), automatic ? T("Automatic") : language_name(S.language_picked), ACT_LANGUAGES, 0, 1,
                automatic ? now : T("Home+ stays in this language, whatever the TV\xE2\x80\x99s is."));
        }
        row(T("Sounds"), S.sounds_off ? T("Off") : T("On"), ACT_SOUNDS, 0, 0, T("A soft tick when focus moves."));
        row(T("Clock"), S.clock24 ? T("24-Hour") : T("12-Hour"), ACT_CLOCK, 0, 0, T("The clock at the top right."));
        if (S.nhidden) {
            snprintf(v, sizeof v, "%d", S.nhidden);
            row(T("Hidden Apps"), v, ACT_HIDDEN, 0, 1, T("Apps you\xE2\x80\x99ve hidden, to show them again."));
        }
        break;
    case PAGE_ACCESS:
        row(T("Presets"), preset_name(S.preset), ACT_DESIGN, PAGE_PRESETS, 1, T("Preview changes before you apply them."));
        row(T("Text & Display"), "", ACT_DESIGN, PAGE_TEXT, 1, T("Text size, contrast, app labels and transparency."));
        row(T("Focus"), "", ACT_DESIGN, PAGE_FOCUS, 1, T("Highlight the selected app or button."));
        row(T("Motion"), "", ACT_DESIGN, PAGE_MOTION, 1, T("Animations, scrolling text and Top Shelf rotation."));
        row(T("Remote Controls"), "", ACT_DESIGN, PAGE_MOTOR, 1, T("Hold time, button repeat and pointer sensitivity."));
        row(T("Audio & Hints"), "", ACT_DESIGN, PAGE_AUDIO, 1, T("Focus sounds, spoken guidance and on-screen tips."));
        S.sheet.it[0].symbol = cc_glyph(ICON_ACCESS, 0);
        S.sheet.it[1].symbol = cc_glyph(ICON_TEXT, 0);
        S.sheet.it[2].symbol = cc_glyph(ICON_FOCUS, 0);
        S.sheet.it[3].symbol = cc_glyph(ICON_STILL, 0);
        S.sheet.it[4].symbol = cc_glyph(ICON_HAND, 0);
        S.sheet.it[5].symbol = cc_glyph(ICON_SOUND, 0);
        break;
    case PAGE_ACCOUNTS:
        if (people_on()) people_row(); /* whose accounts these are */
        if (S.rail_stremio || stremio_installed())
            account_row("Stremio", S.rail_stremio ? T("Signed In") : T("Not Signed In"), S.rail_stremio ? ACT_ACCOUNT_ASK : ACT_MEDIA_LINK, SRC_STREMIO,
                T("What you\xE2\x80\x99re partway through, with your Trakt progress."));
        if (S.origin_paired || app_by_id(STREMIO_ORIGIN_APP)) /* (paired, its titles play from their start too) */
            account_row("Stremio Origin", S.origin_paired ? T("Paired") : T("Not Paired"), S.origin_paired ? ACT_ACCOUNT_ASK : ACT_SO_PAIR,
                ACCOUNT_STREMIO_ORIGIN, T("Play From Beginning, on a title in its Top Shelf."));
        account_row("Trakt", S.trakt_connected ? T("Connected") : S.trakt_configured ? T("Not Connected") : T("Not Set Up"),
            S.trakt_connected ? ACT_ACCOUNT_ASK : S.trakt_configured ? ACT_TRAKT_LINK : ACT_KEYS, SRC_COUNT, /* SRC_COUNT: Trakt */
            T("Paused playback, in Stremio\xE2\x80\x99s Top Shelf."));
        for (int src = SRC_JELLYFIN; src < SRC_COUNT; src++)
            if (S.src_connected[src] || source_installed(src))
                account_row(SRC_NAME[src], S.src_connected[src] ? T("Connected") : T("Not Connected"),
                    S.src_connected[src] ? ACT_ACCOUNT_ASK : ACT_MEDIA_LINK, src, T("What you\xE2\x80\x99re partway through on your server."));
        if (S.youtube_connected || app_by_id(YOUTUBE_APP)) /* its Google client first: the keys page */
            account_row("YouTube", S.youtube_connected ? T("Connected") : S.youtube_configured ? T("Not Connected") : T("Not Set Up"),
                S.youtube_connected ? ACT_ACCOUNT_ASK : S.youtube_configured ? ACT_YOUTUBE_LINK : ACT_KEYS, ACCOUNT_YOUTUBE,
                T("New videos from your subscriptions, in YouTube\xE2\x80\x99s Top Shelf."));
        row("TMDB", S.tmdb_configured ? T("Set Up") : T("Not Set Up"), ACT_KEYS, 0, 0, T("What\xE2\x80\x99s popular on your streaming apps."));
        if (!people_on()) people_row();
        sheet_body(T("Each app\xE2\x80\x99s Continue Watching, or what\xE2\x80\x99s popular on it,\nshows when you focus it in the top row."));
        break;
    case PAGE_TV:
        for (int i = 0; i < S.nsettings && S.sheet.n < MAX_SHEET - 1; i++) {
            settings_row(S.settings[i].label, "", ACT_LAUNCH_ID, 0, 1, 0);
            copy_id(S.sheet.it[S.sheet.n - 1].id, S.settings[i].id);
        }
        break;
    case PAGE_ABOUT: { /* (its notices are a sheet of their own, Acknowledgements: a page's words are SHEET_BODY_LINES lines at most) */
        char home[240], keys[240], about[800]; /* three lines: Home+, the remote, the licence */
        const char *version = S.svc_version[0] ? S.svc_version : "\xE2\x80\x93";
        if (S.svc_elevated) text_fmt(home, sizeof home, T("Home+ %s, set up with Homebrew Channel"), version);
        else text_fmt(home, sizeof home, T("Home+ %s, not set up yet"), version);
        if (S.last_unknown_key) text_fmt(keys, sizeof keys, T("Last remote key Home+ ignored: %d"), S.last_unknown_key);
        else text_fmt(keys, sizeof keys, "%s", T("Every remote key so far is one Home+ knows."));
        text_fmt(about, sizeof about, "%s\n%s\n%s", home, keys, T("MIT licence \xC2\xB7 github.com/pbalazaar/home-plus"));
        sheet_body(about);
        settings_row(T("Check for Updates"), S.svc_version, ACT_UPDATE_CHECK, 0, 1, 0);
        settings_desc(T("Check for a newer Home+ release."));
        settings_row(T("Automatic Update Checks"), S.updates_automatic ? T("On") : T("Off"), ACT_UPDATE_AUTO, 0, 0, 0);
        settings_desc(T("Check daily and show a notice when an update is available."));
        /* for a phone: a QR code each (actions.c), Home+'s page and the form for a report from this TV */
        row(T("Home+ on GitHub"), "", ACT_ABOUT_CODE, 0, 1, T("The guide, the source and new releases, on your phone."));
        row(T("Compatibility Report"), "", ACT_ABOUT_CODE, 1, 1, T("Say how Home+ runs on this TV, from your phone."));
        row(T("Acknowledgements"), "", ACT_ABOUT_NOTICES, 0, 1, T("Notices for the services Home+ works with."));
        settings_row(T("Remove Home+"), "", ACT_REMOVE_ASK, 0, 1, 1);
        settings_desc(T("Undoes everything Home+ set up, then uninstalls it."));
        break;
    }
    }
    S.sheet.side = side;
    S.sheet.cat = cat;
    S.sheet.page = side ? PAGE_MAIN : page;
    S.sheet.parent = side ? 0 : PAGE_MAIN; /* Back: from a page to the list, from the list out */
    S.sheet.parent_index = cat;
    /* back on the row it was on, already scrolled to it */
    int rows = split_rows();
    S.sheet.index = index > 0 && index < S.sheet.n ? index : 0;
    S.sheet.first = keep_in_view(0, S.sheet.index, rows, S.sheet.n, rows > 4);
    S.sheet.scroll = (float)S.sheet.first;
}

/* from the list on the left into the page on show (App Tiles: on the look that's on) */
void settings_enter(void)
{
    if (!S.sheet.split || !S.sheet.side || !S.sheet.n) return;
    int page = S.sheet.cat_page[S.sheet.cat];
    settings_page(page, page == PAGE_ICONS ? S.icon_look : 0);
    if (page == PAGE_HOME) net_get_json("/api/home", TAG_HOME, 0, 0);
}

/* Left or Right on a row that steps: as OK would, a step back for Left */
static void settings_step(int dir)
{
    SheetItem it = S.sheet.it[S.sheet.index];
    S.at_page = S.sheet.page;
    S.at_index = S.sheet.index;
    S.at_parent_index = S.sheet.parent_index;
    snd_play(focus_tick(), focus_x());
    run_action(it.act, dir < 0 ? -1 : it.arg, it.id);
}

/* Settings' own keys (1: handled). Up and Down in the list show each page; Right or OK goes into it.
 * In a page, Left and Right change a row in place; elsewhere Left goes back to the list. */
int settings_keydown(SDL_Keycode k)
{
    if (!S.sheet.split) return 0;
    if (S.sheet.side) {
        if (k == SDLK_UP && S.sheet.cat > 0) settings_page(PAGE_MAIN, S.sheet.cat - 1);
        else if (k == SDLK_DOWN && S.sheet.cat < S.sheet.ncat - 1) settings_page(PAGE_MAIN, S.sheet.cat + 1);
        else if (k == SDLK_RIGHT) settings_enter();
        else return k == SDLK_UP || k == SDLK_DOWN || k == SDLK_LEFT;
        return 1;
    }
    if (k != SDLK_LEFT && k != SDLK_RIGHT) return 0;
    if (S.sheet.index < 0 || S.sheet.index >= S.sheet.n) {
        if (k == SDLK_LEFT) settings_page(PAGE_MAIN, S.sheet.cat);
        return 1;
    }
    SheetItem *it = &S.sheet.it[S.sheet.index];
    if (it->swatches) return 0; /* Tinted's colours: input.c */
    if (settings_steps(it->act)) settings_step(k == SDLK_RIGHT ? 1 : -1);
    else if (k == SDLK_LEFT) settings_page(PAGE_MAIN, S.sheet.cat);
    return 1;
}

/* The pointer over Settings (1: something OK acts on). Over the list, it shows that page; over a row,
 * focus goes there, into the page. Mirrors draw_split()'s layout. */
int settings_pointer(int mx, int my, int apply)
{
    float px = S.sheet.px, py = S.sheet.py;
    if (mx >= px + PAD && mx < px + SIDE_W - PAD / 2) {
        float top = py + PAD + S.sheet.th + 32;
        int c = CAT_FIRST + (int)floorf((my - top) / (CAT_H + SPLIT_CAT_GAP));
        if (my < top || c < 0 || (S.large_text && c >= CAT_FIRST + 8) || c >= S.sheet.ncat) return 0;
        if (apply && (!S.sheet.side || S.sheet.cat != c)) settings_page(PAGE_MAIN, c);
        return 1;
    }
    if (mx < S.sheet.lx || mx > S.sheet.lx + S.sheet.lw || my < S.sheet.ly) return 0;
    int i, rows = split_rows();
    for (i = 0; i < S.sheet.n; i++) {
        float y = split_row_y(i);
        if (my >= y && my < y + split_height(i) && i - S.sheet.scroll < rows) break;
    }
    if (i == S.sheet.n) return 0;
    if (apply) {
        if (S.sheet.side) {
            int first = S.sheet.first;
            settings_page(S.sheet.cat_page[S.sheet.cat], i);
            S.sheet.first = first, S.sheet.scroll = (float)first; /* (as it is, under the pointer) */
        } else {
            S.sheet.index = i;
        }
    }
    return 1;
}

/* after changing a setting: its page again, on the same row */
void settings_again(void)
{
    if (!S.at_page) return;
    settings_page(S.at_page, S.at_index);
}

float swatch_x(float bx, float bw, int i)
{
    return bx + bw - 36 - SWATCH_D / 2.0f - (NTINTS - 1 - i) * SWATCH_PITCH;
}

/* the colour under the pointer on that row, or -1 */
int swatch_at(float mx)
{
    float bx = S.sheet.split ? S.sheet.lx : S.sheet.px + PAD, bw = S.sheet.split ? S.sheet.lw : S.sheet.pw - 2 * PAD;
    for (int i = 0; i < NTINTS; i++)
        if (fabsf(mx - swatch_x(bx, bw, i)) < SWATCH_PITCH / 2.0f) return i;
    return -1;
}

/* Tinted takes colour i: the tiles behind the sheet change, its row says the colour's name */
void icon_tint_set(int i)
{
    char body[48];
    int index = S.sheet.index;
    S.icon_tint = i;
    snprintf(body, sizeof body, "{\"iconTint\":\"%s\"}", TINTS[i].name);
    net_post("/api/prefs", body, 0);
    settings_page(PAGE_ICONS, index);
}

void open_settings_sheet(void)
{
    settings_page(PAGE_MAIN, 0);
}

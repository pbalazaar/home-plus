/* Home+ native: the launcher's shared layout, types and state (S, its one global), and what each of its files
 * offers the others. render.h, gfx.h, net.h, sound.h and lang.h are the libraries under it.
 *
 * Its files, each with a feature's data, logic and drawing:
 *   main.c      start-up, the frame loop, update()          results.c  the service's answers
 *   apps.c      the app list, your layout, launching        shelf.c    the Top Shelf and its carousel
 *   cc.c        the Control Center                          cc_list.c  its lists and gallery
 *   design.c    welcome, remote and accessibility layouts
 *   access.c    accessibility choices and focus speech
 *   sheet.c     sheets (menus)                              settings.c Settings' pages
 *   actions.c   what sheets' buttons do                     recents.c  Recents (the App Switcher)
 *   updates.c   release notices                             language.c the language in use, and a change of it
 *   setup.c     first run                                   accounts.c signing in (Stremio, Jellyfin, Plex, Trakt, YouTube)
 *   input.c     keys, the pointer, focus                    idle.c     the idle wait, OLED care, offscreen
 *   draw.c      shared drawing, the home screen             tiles.c    an icon's logo and cover
 *   util.c      small helpers                               perf.c     frame timing (off unless asked)
 *   origin.c    Stremio Origin: pairing, for its titles from their start
 *   wallpaper.c a picture of your own, behind apps with no artwork and behind the apps below the first row
 *   inputs.c    the inputs' row: Live TV and the inputs in use, above the dock
 *   shaders.c   the shader programs' compiled form, on its way to the service for the next start
 *   watching.c  every account's Continue Watching as one row: the Control Center's last tab
 *   icon.c      an icon's tile worked out from its pixels, on a network worker (no GPU, nor S) */
#ifndef HOMEPLUS_HOME_H
#define HOMEPLUS_HOME_H

#include <math.h>

#include <SDL.h>

#include "cJSON.h"
#include "gfx.h"
#include "lang.h"
#include "net.h"
#include "sound.h"

/* ------------------------------------------------------------------ layout */

/* Spacing system, measured from Apple's tvOS 26 Home screen: the dock spans
 * x 48-1872 and y 785-1015, and inside it six columns of 5:3 tiles sit 50 px
 * apart, 43 px from its ends and 40 px from its top and bottom. Containers keep
 * their corners concentric with their content (outer radius = inner radius +
 * padding). The Top Shelf text, the rail and the top bar line up with the
 * dock's edges. */
#define W 1920
#define H 1080
#define SAFE_X 80
#define SAFE_Y 60
#define COLS (S.columns == 4 || S.columns == 5 ? S.columns : 6)
#define GRID_W (COLS == 4 ? 378 : COLS == 5 ? 300 : TILE_W)
#define GRID_H (COLS == 4 ? 228 : COLS == 5 ? 181 : TILE_H)
#define HOLD_MS (S.hold_ms > 250 ? S.hold_ms : LONG_PRESS_MS)
#define TILE_W 248
#define TILE_H 150
#define TILE_R 22                      /* every card's corner: app tiles, Continue Watching, the big Top Shelf tile */
#define PAD 40                         /* the dock's padding above and below the tiles */
#define PAD_X 43                       /* and at its ends */
#define DOCK_X 48                      /* glass platform behind the top row, almost the screen's width */
#define DOCK_W (W - 2 * DOCK_X)
#define GAP_X ((DOCK_W - 2 * PAD_X - COLS * GRID_W) / (COLS - 1)) /* 50 */
#define LEFT (DOCK_X + PAD_X)          /* first column */
#define RIGHT (W - DOCK_X)             /* the top bar ends where the dock does */
/* Always-visible captions sit inside the glass. Keep the bottom edge fixed
 * and leave space for focus growth and the hold indicator above the text. */
#define NAME_SPACE (S.show_names ? 48 + 8 * S.large_text : 0)
#define NAME_CENTER ((PAD + NAME_SPACE) / 2)
#define DOCK_H (GRID_H + 2 * PAD + NAME_SPACE)
#define DOCK_Y (1015 - DOCK_H)
#define GRID_SCROLL_TOP 32  /* top of the dock once the second row has focus */
#define GRID_TOP (DOCK_Y + PAD)
#define ROW_H (GRID_H + (S.show_names ? 100 + 8 * S.large_text : 80))            /* the next row peeks out under the dock; labels sit in the gap */
#define FOCUS_SCALE 1.20f
#define LONG_PRESS_MS 650
#define ROTATE_MS 10000                /* the Top Shelf carousel turns to its next title */
#define PAGE_WAIT_MS 1200              /* the longest the Top Shelf waits for a page's picture */
#define SKEL_MS 250                    /* a wait longer than this shows placeholders (a skeleton) */
#define BACK_MS 700                    /* back from another app, the home screen comes into focus */
#define MAX_DOTS 16                    /* its position, as dots */
#define OVERVIEW_LINES 4               /* provider synopsis lines in the Top Shelf */
#define BAR (S.large_text ? 68 : 56)                         /* the clock capsule (34 + 68 = 102, clear of Settings at y=110) */
#define TOP_Y (S.large_text ? 34 : 52)                       /* where tvOS 26 has it */
#define TOP_DOT (BAR - 10)             /* the profile picture at its end, as tvOS's */
#define SW_W 680                       /* App Switcher cards: the app's tile, large */
#define SW_H (SW_W * TILE_H / TILE_W)
#define SW_PITCH (SW_W + 80)
#define SW_CY 500                      /* their centre line */
#define CW_W 520                       /* Continue Watching's cards (watching.c): a row from the left, as the Apple TV app's */
#define CW_H (CW_W * 9 / 16)
#define CW_PITCH (CW_W + 40)
#define CW_Y 380                       /* their top */
#define CW_WHOLE 3                     /* how many are whole on screen */
#define SHEET_BH 80                    /* sheet buttons, and the gap between them */
#define SHEET_GAP 16
#define SHEET_TINT 16, 16, 20, 135 /* sheets' glass: dark tint, 53% */
#define SHEET_W 720                    /* a sheet (Settings' are wider: a label and its value) */
#define SHEET_TITLE_PX 30              /* its title, its words, its buttons */
#define SHEET_BODY_PX 26
/* Settings: two panes, its pages listed on the left and the one on show on the right */
#define SPLIT_W 1600
#define SPLIT_H 860
#define SPLIT_SIDE 460                 /* the list of pages, from the panel's left edge to the line */
#define SPLIT_CAT 64                   /* a page's name in it, and the gap between them */
#define SPLIT_CAT_GAP 6
#define SPLIT_ROW 96                   /* a row on the right: its name, and a line on what it does */
#define SPLIT_GAP 12
#define SPLIT_TITLE_PX 40
#define SPLIT_DESC_PX 24
#define SIDE_W (S.large_text ? 510 : SPLIT_SIDE)
#define CAT_H (S.large_text ? 76 : SPLIT_CAT)
#define CAT_FIRST (S.large_text && S.sheet.cat >= 8 ? S.sheet.cat - 7 : 0)
#define ROW_PX (S.large_text ? 36 + 2 * S.large_text : SHEET_BUTTON_PX)
#define COMPACT_ROWS (S.sheet.cat_page[S.sheet.cat] == PAGE_ACCESS || S.sheet.cat_page[S.sheet.cat] == PAGE_HOME)
#define REMOTE_ROWS (S.sheet.cat_page[S.sheet.cat] == PAGE_HOME)
#define SET_ROW (S.large_text ? 118 : REMOTE_ROWS ? 77 : COMPACT_ROWS ? 85 : SPLIT_ROW)
#define SET_GAP (S.large_text ? 22 : COMPACT_ROWS ? 10 : SPLIT_GAP)
#define SPLIT_HINT_PX 22
#define MAX_CATS 12
#define SHEET_BUTTON_PX 31
#define RED_ON_GLASS 255, 90, 80       /* what can't be undone: its label on glass, */
#define RED_ON_WHITE 215, 40, 40       /* and on a focused (white) button */
#define ICON_FIT 256                   /* icons feed logos, covers and the big Top Shelf tile */
#define THUMB_FIT_W 480                /* rail thumbnails: cards, and briefly the background */
#define THUMB_FIT_H 270
#define TEXT_STATIC 218                /* OLED: static text stays at ~85% white */
#define TEXT_SECONDARY 179             /* 70%: values, details, sheets' words, hints */
#define TEXT_TERTIARY 140              /* 55%: group names, a row's âº, Settings' values */
/* Soften bright remote instructions, retaining their original contrast when requested. */
#define HINT_ALPHA 214
#define HINT_OPACITY (S.high_contrast || S.reduce_transparency ? 1.0f : HINT_ALPHA / 255.0f)
#define HINT_PX 26                     /* a hint: what the remote's keys do here */
#define HEADING_PX 27                  /* the clock, and the Top Shelf's heading as big */
#define RAIL_TEXT_MAX_W (W / 2 - LEFT - 5) /* the Top Shelf's words: in the left half, with their shadow */
#define BACKDROP_IMAGE_OPACITY 0.8f    /* a picture of the Top Shelf's, on black */
#define BLUR_DIM 110                   /* the blurred picture behind the grid and Recents, dimmed (of 255) */

#define MAX_APPS 128
#define MAX_INPUTS 12
#define INPUTS_H 51                    /* the inputs' row (inputs.c): glass capsules between the Top Shelf and the dock */
#define INPUTS_Y (DOCK_Y - 12 - INPUTS_H)
#define SHELF_FOOT (S.ninputs ? INPUTS_Y : DOCK_Y) /* where the Top Shelf's words end: above the inputs' row, or the dock */
#define MAX_RAIL 16
#define MAX_SHEET 64
#define MAX_LANGUAGES 32
#define ID_LEN 160

enum { TAG_APPS = 1, TAG_LAYOUT, TAG_STREMIO, TAG_MEDIA_LINK, TAG_MEDIA_STATUS, TAG_QR, TAG_ICON, TAG_ART, TAG_RAIL_LOGO, TAG_RAIL_BG, TAG_FEATURED, TAG_CONTROL, TAG_LAUNCH, TAG_RESUME, TAG_WAKE,
       TAG_SYSTEM, TAG_TRAKT_LINK, TAG_TRAKT_STATUS, TAG_RUNNING, TAG_CLOSED, TAG_HOME, TAG_HOME_SET, TAG_KEY_SET,
       TAG_STATUS, TAG_ELEVATE, TAG_RESTART, TAG_UNINSTALL,
       TAG_PREFS, TAG_ACCESS, TAG_EVENTS, TAG_DELETED, TAG_KEYS, TAG_KEYS_STATUS, TAG_RECS, TAG_YOUTUBE_LINK, TAG_YOUTUBE_STATUS,
       TAG_SO_PAIR, TAG_SO_STATUS, TAG_SO_CODE, TAG_UPDATES, TAG_UPDATE_ACTION, TAG_LANGUAGE, TAG_ACCOUNTS,
       TAG_WALLPAPER /* what the service says about the wallpaper */, TAG_WALL /* its picture */, TAG_WALL_NEXT /* Next Picture */,
       TAG_WATCHING /* every account's Continue Watching */, TAG_WATCH_PIC, TAG_PEOPLE };

/* Media sources: each one's Continue Watching is the Top Shelf of its own app */
enum { SRC_NONE, SRC_STREMIO, SRC_JELLYFIN, SRC_PLEX, SRC_EMBY, SRC_COUNT };
#define SRC_FEATURED (SRC_COUNT + 1)   /* a streaming app's popular titles (TMDB); not an index */
#define ACCOUNT_YOUTUBE (SRC_COUNT + 2) /* Settings -> Accounts: YouTube's sign-in (SRC_COUNT: Trakt's) */
#define YOUTUBE_APP "youtube.leanback.v4" /* its Top Shelf has your subscriptions, signed in */
#define ACCOUNT_STREMIO_ORIGIN (SRC_COUNT + 3) /* Settings -> Accounts: Home+ paired with Stremio Origin */
#define STREMIO_ORIGIN_APP "tv.stremioorigin.app" /* a Stremio for webOS that opens a title Home+ names (origin.c) */
#define ACCOUNT_PEOPLE (SRC_COUNT + 5) /* Settings -> Accounts: its row for the household (people.c) */
#define PEOPLE_MAX 6 /* the service's PEOPLE_MOST and PEOPLE_COLORS (service/src/people.h) */
#define KEYS_PERSON (SRC_COUNT + 6) /* the phone's page, opened for a person's name (keys_for) */
#define KEYS_WALLPAPER (SRC_COUNT + 4) /* the phone's page, opened for a wallpaper: a picture, or an album's link (keys_for) */

/* Control Center, like tvOS's: opened from the clock, its controls float under it on the
 * right, on Apple's grid of four round-button-sized units (91 px, 20 px apart). Which
 * controls, in what order and size, comes from the service, and is yours to change (like
 * iOS 18's): each takes the first space it fits, in order. */
#define CC_U 91
#define CC_G 20
#define CC_ROWS 7       /* the rows under the clock (the service's 28 units); editing's hint and Reset still fit under them */
#define MAX_CC 28       /* the service caps the list at 28 units */
#define MAX_CAT 32      /* the catalogue */
#define CC_TITLE_PX 19  /* a pill's name: "Sleep Timer" and "Eye Comfort" fit, with room either side */
#define CC_LIST_ROW_H 56 /* a list in the Control Center's place (Picture Mode, Inputs): its rows, */
#define CC_LIST_GAP 6    /* the gap between them, */
#define CC_LIST_HEAD 66  /* and its title's band */
#define CC_LIST_PX 24    /* a row's name, and its tick */
#define CC_DETAIL_PX 18  /* a row's detail: "Nothing Connected" */
/* With Large Text (Settings -> Accessibility) its words grow as over other apps (ControlCenterView.qml): names and
 * values two pixels a step, hints (and toasts, which are their size) three, a list's rows (and the names over
 * Recents' cards) four. Where the room is fixed they're made with text_fit(), which keeps whole what fitted at the
 * usual size. */
#define CC_BIG(px) ((px) + 2 * S.large_text)
#define HINT_BIG (HINT_PX + 3 * S.large_text)
#define LIST_BIG(px) ((px) + 4 * S.large_text)

/* A control on show: what the service says it is, and where it's placed (cc_pack) */
typedef struct {
    char id[24], kind[8], title_s[96], name_s[96], value_s[120]; /* name: the whole one (the tile's may be short) */
    int icon, units, on, stateful, available; /* units: 1 Small, 2 Wide, 4 Large; stateful: it can be off */
    int col, row, w, h;              /* on the grid; row -1: no room for it */
    Tex *title, *value;
    int tw, th, vw, vh;
    float s, sv;                     /* focus */
    Uint32 flash, shake;             /* a Small stepper's new value shows for a moment; a refusal shakes it */
} CCItem;

/* Settings pages (a sheet's page; 0 = not a Settings page) */
enum { PAGE_MAIN = 1, PAGE_HOME, PAGE_DISPLAY, PAGE_CC, PAGE_ACCESS, PAGE_ACCOUNTS, PAGE_TV, PAGE_ABOUT, PAGE_CONFIRM, PAGE_SIGNIN, PAGE_ICONS,
       PAGE_WELCOME, PAGE_KEYS, PAGE_GENERAL, PAGE_SO_CODE /* Stremio Origin's code, typed (origin.c) */, PAGE_UPDATES, PAGE_LANGUAGE_OFFER, PAGE_LANGUAGES,
       PAGE_PEOPLE, PAGE_PERSON /* the household, and one of them (people.c) */,
       PAGE_GUIDE, PAGE_ADVANCED, PAGE_TRIAL, PAGE_PRESETS, PAGE_TEXT, PAGE_FOCUS, PAGE_MOTION, PAGE_MOTOR, PAGE_AUDIO,
       PAGE_HOME_CHOICE };

/* zones: what the remote is moving through */
enum { ZONE_GRID, ZONE_RAIL, ZONE_TOP, ZONE_INPUTS };
/* how app tiles look (Settings -> App Tiles): their own colours; dark tiles;
 * glass with white logos; glass in a colour */
enum { LOOK_DEFAULT, LOOK_DARK, LOOK_CLEAR, LOOK_TINTED };
enum { SHELF_DETAILS_OFF, SHELF_DETAILS_COMPACT, SHELF_DETAILS_FULL };
/* Tinted's colours: Apple's system colours, as on a dark screen */
static const struct {
    const char *name;
    Uint8 rgb[3];
} TINTS[] = { { TN("Red"), { 255, 69, 58 } },    { TN("Orange"), { 255, 159, 10 } }, { TN("Yellow"), { 255, 214, 10 } },
              { TN("Green"), { 48, 209, 88 } },  { TN("Teal"), { 64, 200, 224 } },   { TN("Blue"), { 10, 132, 255 } },
              { TN("Indigo"), { 94, 92, 230 } }, { TN("Purple"), { 191, 90, 242 } }, { TN("Pink"), { 255, 55, 95 } },
              { TN("Graphite"), { 142, 142, 147 } } };
#define NTINTS (int)(sizeof TINTS / sizeof TINTS[0])
static const char *const LOOK_NAME[] = { TN("Default"), TN("Dark"), TN("Clear"), TN("Tinted") };
#define TINT_INDIGO 6
/* The top bar is one thing, as tvOS's: a capsule with the time and the picture of whoever's in use, which opens the Control
 * Center (Recents is Back on the first app, or Red; Inputs are the remote's Input key). Open, tabs take the capsule's place:
 * who's in use, the controls, Continue Watching. */
enum { CC_PEOPLE, CC_CONTROLS, CC_WATCHING, CC_TABS };
#define CC_TAB_PITCH (BAR + 8)
#define CC_TABS_W (BAR + (CC_TABS - 1) * CC_TAB_PITCH)
/* ...the lists S.cc.list opens in the controls' place: a control's (Picture Mode, Inputs), the gallery, and a tab's */
enum { CC_LIST_MODES = 1, CC_LIST_INPUTS, CC_LIST_GALLERY, CC_LIST_PEOPLE, CC_LIST_WATCHING };
#define MAX_RUNNING 32
#define MAX_WATCH 24 /* the service's most (shelf.c); MAX_RUNNING at most */
#define MAX_SYS 16

typedef struct {
    char id[ID_LEN], title[ID_LEN], icon[ID_LEN + 16], art[ID_LEN + 16];
    Uint8 col[3];
    int has_col, fullbleed;
    Tex *icon_tex, *art_tex, *label, *big;
    Tex *logo_tex;          /* the icon's logo, background keyed out and trimmed (tiles) */
    Tex *cover_tex;         /* made from the icon, for the Top Shelf when the app has no artwork */
    float logo_w, logo_h, logo_r; /* its size on a tile, and corner radius for picture icons */
    float ink_ref, ink_span;      /* the luminance its logo stood out from (-1: none), and the most it did */
    float ink_tint;               /* its logo is grey or white on a coloured icon: on a dark tile it takes that colour */
    int icon_state, art_state; /* 0 idle, 1 loading, 2 ready, 3 failed */
    int icon_gen;           /* the request belonging to this slot's icon */
    int feat; /* a streaming service with popular titles (TMDB): 0 not asked, 1 asking, 2 yes, 3 no */
    int feat_refresh; /* saved detail preferences need fresh cards, after any request already on its way */
    int feat_recs;    /* its last carousel was its own recommendations (it publishes some: Hide Recommendations) */
    int feat_subs;    /* ... or the owner's YouTube subscriptions (nothing to hide: Settings -> Accounts signs out) */
    int removable, deleted; /* it can be deleted from the TV; it was, and the app list hasn't caught up */
    int input, active;      /* Live TV or an input in use: a capsule of the inputs' row (inputs.c); the one in front last */
    int hdmi_grid;          /* input shown in the grid independently of the row */
    int listed;             /* ...that webOS lists as an app to show: a tile while the row is off */
    int row;                /* ...its place among the inputs (S.apps has a listed one where webOS lists its app) */
    char device[64];        /* ...and what's plugged in ("PS5") */
    Tex *in_name, *in_dev;
    int in_px;              /* ...the size they were made at */
    int inw, inh, idw, idh;
    int lw, lh, bw, bh;
    float s, sv; /* focus animation 0..1, and its spring velocity */
    float in_s, in_sv; /* the capsule can be on screen at the same time as the tile */
} App;

/* A title in the Top Shelf carousel: Continue Watching, or popular on a streaming service */
typedef struct {
    char id[64], type[16], name[200], bg[40], logo[40], genre[128], overview[512];
    char note[120]; /* what the service says after the rest (a video's length and age: "13 min  ·  3 hours ago") */
    float progress, rating;
    int season, episode, remaining, year;
    Tex *bg_tex, *logo_tex, *title_tex, *title2_tex, *meta_tex, *resume_tex, *overview_tex[OVERVIEW_LINES]; /* title2: a long one's second line */
    int texts_made; /* title and detail textures are made (either can be NULL: a name with nothing to draw) */
    int bg_state, logo_state; /* 0 idle, 1 loading, 2 ready, 3 there's none; 4 couldn't be had now, 5 ...and is asked for again (pics_again) */
    int tw, th, t2w, t2h, mw, mh, rw, rh, ow[OVERVIEW_LINES], oh[OVERVIEW_LINES], lw, lh;
} RailItem;

/* A picture the Top Shelf can show: app i's artwork, its glow (its icon blurred, with its
 * tile large; the cover: the glow alone), title i's picture, held picture i (one whose
 * owner let go of it while it was on show, kept until something covers it), or the
 * wallpaper (the owner's own picture, where an app has none: the same behind each, i 0). */
enum { PIC_NONE, PIC_ART, PIC_GLOW, PIC_COVER, PIC_RAIL, PIC_HELD, PIC_WALL };
typedef struct { int kind, i; } Pic;

typedef enum { ACT_NONE, ACT_MOVE, ACT_FRONT, ACT_SORT, ACT_HIDE, ACT_DELETE_ASK, ACT_DELETE, ACT_UNHIDE, ACT_UNHIDE_ALL, ACT_CANCEL,
               ACT_LAUNCH_ID, ACT_PLAY_START, ACT_TRAKT_LINK, ACT_TRAKT_UNLINK, ACT_MEDIA_LINK, ACT_MEDIA_UNLINK, ACT_ACCOUNT_ASK, ACT_UP, ACT_KEYS, ACT_SHELF,
               ACT_HOME_MODE, ACT_DEFAULT_HOME, ACT_STARTUP, ACT_SOUNDS, ACT_SHELF_DETAILS,
               ACT_SETUP_RETRY, ACT_HOME_YES, ACT_HOME_NO, ACT_WELCOME_NEXT, ACT_WELCOME_SKIP, ACT_HOME_TOGGLE, ACT_REMOVE_ASK, ACT_REMOVE,
               ACT_ACCESSIBILITY, ACT_REDUCE_MOTION, ACT_REDUCE_TRANSPARENCY, ACT_CC_BLUR_VIDEO, ACT_INPUTS_ROW,
               ACT_PAGE, ACT_CLOCK, ACT_DIM, ACT_OFF, ACT_ORBIT, ACT_CALM, ACT_HIDDEN, ACT_SETTINGS_KEY, ACT_INPUT_KEY,
               ACT_ICON_LOOK, ACT_ICON_TINT, ACT_UPDATE_CHECK, ACT_UPDATE_AUTO, ACT_UPDATE_KEEP, ACT_UPDATE_OPEN,
               ACT_CC_EDIT, ACT_CC_ADD, ACT_CC_SIZE, ACT_CC_REMOVE, ACT_CC_RESET, ACT_HOME_CHOOSER, ACT_RECS,
               ACT_YOUTUBE_LINK, ACT_YOUTUBE_UNLINK, ACT_SO_PAIR, ACT_SO_DIGIT, ACT_SO_CANCEL, ACT_SO_FORGET,
               ACT_ABOUT_CODE, ACT_ABOUT_NOTICES, ACT_LANGUAGES, ACT_LANGUAGE, ACT_LANGUAGE_OFFER, ACT_LANGUAGE_REPORT, ACT_DESIGN, ACT_ACCESS_STEP, ACT_PRESET,
               ACT_TRIAL, ACT_GUIDE, ACT_FINISH_LOOK, ACT_REMOTE_RESET, ACT_WALLPAPER, ACT_WALL_EVERY, ACT_ARTLESS,
               ACT_PEOPLE, ACT_PERSON, ACT_PERSON_USE, ACT_PERSON_CHOICE, ACT_PERSON_NAME, ACT_PERSON_COLOR, ACT_PERSON_REMOVE } Action;

/* First run: the service has to be running and elevated (root, via Homebrew
 * Channel) before Home+ can list apps. Each step that can fail has a screen. */
#define APPS_AGAIN_MS 500 /* how soon the apps are asked for again when there were none */
#define LOOK_MS 200 /* how often the service is looked for while it starts: it's up within a second or so */
enum { SETUP_CHECK, SETUP_STARTING, SETUP_ELEVATING, SETUP_RESTARTING, SETUP_NO_HBC, SETUP_DENIED,
       SETUP_FAILED, SETUP_OLD, SETUP_REMOVING, SETUP_DONE };
/* ...then, the first time, the welcome steps (PAGE_WELCOME): a sheet each, the ones this TV has a use for */
enum { WELCOME_HELLO, WELCOME_LANGUAGE, WELCOME_HOME, WELCOME_TILES, WELCOME_COUNT };
#define HBC_ELEVATE "luna://org.webosbrew.hbchannel.service/elevateService"
#define HBC_APP "org.webosbrew.hbchannel" /* the Homebrew Channel itself: where a release is installed (updates.c) */
#define SHEET_BODY_LINES 8 /* a sheet's words: lines at most, its paragraphs wrapped (sheet_body) */
#define IDLE_DIM_MS (2 * 60 * 1000)  /* defaults; /api/prefs dimMinutes / offMinutes override */
#define IDLE_OFF_MS (10 * 60 * 1000)
#define IDLE_NEVER 0xFFFFFFFFu /* Settings: never dim / never turn off */
#define REST_MS 5000 /* nothing pressed for so long: nobody's at the remote (rest_tell) */

typedef struct {
    Action act;
    int arg;
    int destructive;
    char id[ID_LEN]; /* ACT_LAUNCH_ID's app; the app of ACT_DELETE_ASK, ACT_DELETE, ACT_UNHIDE and ACT_RECS; ACT_PLAY_START's title */
    Tex *tex;
    int w, h;
    Tex *val; /* Settings rows: the current value, drawn on the right */
    int vw, vh;
    int chevron; /* opens a page */
    int check;   /* the choice that's on: a tick on the right (its label still in the middle) */
    int swatches; /* Tinted's colours, the one that's on ringed: Left and Right pick another */
    Tex *desc;   /* Settings: a line on what the row does, under its name */
    int dw, dh;
    char spoken[256];
    Tex *symbol; /* borrowed from the shared glyph cache */
    int keypad;  /* the code sheet's digits, a row of keys: Left and Right pick one, OK types it (origin.c) */
} SheetItem;

typedef struct {
    SDL_Window *win;
    Font *f_medium, *f_semi, *f_bold;

    /* top bar: a label under the focused button, and the Top Shelf hint while it has focus */
    Tex *top_hint;
    int top_hw, top_hh;
    Tex *rail_hint, *rail_browse, *launch_tex; /* "Press OK to open Stremio", and while browsing; "Opening Netflix…" */
    int rail_hint_w, rail_hint_h, rail_browse_w, rail_browse_h, launch_w, launch_h;
    Tex *rail_plays; /* while browsing a paired Stremio Origin's titles: "OK plays" (made when first needed) */
    int rail_plays_w, rail_plays_h;
    int launching, launch_item; /* OK on a tile: it breathes until the app is in front */
    Uint32 launch_at;

    App apps[MAX_APPS];
    int napps, generation; /* generation: bumps when the app list is rebuilt */
    int icon_gen;          /* incremented for each icon request */
    Uint64 apps_sig;
    int apps_sig_n;
    int items[MAX_APPS + 1], nitems; /* indices into apps; -1 = "Hidden" tile */

    char order[MAX_APPS][ID_LEN];
    int norder;
    char hidden[MAX_APPS][ID_LEN];
    int nhidden;
    char recs_hidden[MAX_APPS][ID_LEN]; /* apps whose own recommendations the owner hid (prefs hiddenRecommendations) */
    int nrecs_hidden;
    char recs_app[ID_LEN];              /* the app whose Hide (or Show) Recommendations is being saved */
    int layout_loaded;

    RailItem rail[MAX_RAIL];      /* the Top Shelf carousel */
    int nrail, rail_connected, rail_index, rail_generation;
    char rail_app[ID_LEN];        /* SRC_FEATURED: whose popular titles */
    char rail_says[2 * ID_LEN + 112]; /* its heading and what OK opens, as their texts were made */
    Uint32 rail_next;             /* when it turns to its next title (0: it isn't turning) */
    Uint32 pics_again;            /* when the pictures that couldn't be had are asked for again (0: as soon as they're wanted) */
    int pics_tries;               /* ...how many times in a row that came to nothing */
    int feat_turn;                /* whose turn it was as that was asked (S.people.turn) */
    int feat_req, tmdb_configured; /* the app whose titles are on the way (-1: none); TMDB set up */
    int rail_trending;            /* SRC_FEATURED: what's trending, not what's on the app */
    char rail_sig[2048];
    char resume_app[ID_LEN], resume_hint[300]; /* the card OK played last: its app, and what that app's toast says if the service doesn't know it */

    int focus, zone; /* ZONE_* */
    int inputs[MAX_INPUTS], ninputs, input_index; /* the inputs' row: indices into apps; its focus (ZONE_INPUTS) */
    int input_first;                /* the first capsule on show: more than fit, the row moves along with the focus */
    int inputs_off, inputs_grid;    /* Display -> Inputs: row off and grid off unless enabled */
    int top_col; /* the column the top bar was entered from */
    float top_s, top_v;

    /* Control Center data from /api/system */
    struct { char id[ID_LEN], label[96]; } settings[MAX_SYS];
    int nsettings;

    int accounts_known;               /* the service has said who's signed in (accounts_read): till then nobody is "Not Signed In" */
    int rail_stremio, trakt_configured, trakt_connected;
    int rail_source, rail_req;        /* whose items the rail holds; the source asked for */
    int src_connected[SRC_COUNT];     /* signed in (Stremio counts Trakt too) */
    int media_poll_src;               /* Jellyfin/Plex sign-in: whose code is on screen */
    int signin_for;                   /* the sign-in sheet's account: a source, or ACCOUNT_YOUTUBE */
    int signin_gen;                   /* the sign-in going on: what the service says about an earlier one (cancelled, or another account's) is dropped */
    Uint32 media_poll;                /* and when to ask again whether it was approved */
    Tex *connect_tex[SRC_COUNT];      /* "Connect … to see Continue Watching" */
    int connect_w[SRC_COUNT], connect_h[SRC_COUNT];
    char home_mode[16]; /* "system", "redirect" (no-flash), "watch", "off" or "chooser" (Home Chooser sets it) */
    int default_home_enabled, default_home_available, startup_enabled;
    char default_home_reason[256];
    char home_error[400];
    int home_pending, home_welcome_next; /* Home changes wait for the service before changing the rows */
    int sounds_off; /* focus sounds switched off in Settings (saved by the service) */
    Uint32 idle_dim_ms, idle_off_ms; /* OLED idle stages (0 = default) */
    int noflash_active, noflash_available; /* available: LG's home page can be replaced, or the key filter can take Home */
    int settings_key, settings_key_available; /* the remote's Settings key opens the Control Center (key filter, LG Input Hook) */
    int input_key;                    /* ... and its Input key, the Control Center's inputs */
    int no_overlay;                   /* nothing can be shown over another app on this TV (webOS 4): the two keys stay LG's */
    int no_lg_home_app;               /* LG's home is no app on this TV (webOS 4.0), so it never comes up before Home+: No Flash is no choice */
    int cc_blur_video, piccap; /* Settings -> Control Center: Blur Over Video (over other apps, with PicCap installed) */
    Uint32 trakt_poll; /* while showing a Trakt code: next status check */
    int youtube_configured, youtube_connected; /* YouTube: its Google client is in (the keys page), signed in */
    int keys_for; /* whose row opened the phone's page: SRC_JELLYFIN for a server's address, SRC_EMBY to sign in,
                   * KEYS_WALLPAPER for a picture; else for the keys */
    Uint32 youtube_poll; /* while showing Google's code: next status check */
    /* Stremio Origin (origin.c): Home+ is paired with it; it was asked for a code (Home+ asks for it when it's back),
     * at origin_asked_at; the card whose Play From Beginning asked, played from its start once they're paired; the
     * code sheet's digits typed, its focused key (0: "1", 9: "0"), its code on the way; where its Cancel goes
     * (Accounts, or 0: closed) */
    int origin_paired, origin_pairing, origin_sending, origin_key, origin_parent, origin_parent_index;
    Uint32 origin_asked_at;
    char origin_title[64], origin_typed[5];
    int moving;
    float scroll, scroll_v; /* grid y offset */
    float scrolled;              /* 0 at the top row, 1 below it */
    int shelf_cur;               /* the item whose Top Shelf it is */
    /* The Top Shelf shows a page: an app's own (its name), or one of its carousel's titles
     * (rail -1: the app's own; -2: none, its carousel left). The next page waits until its
     * picture is in (PAGE_WAIT_MS at most), so a title never sits on another's picture, and
     * the picture on show stays underneath until the new one has covered it. */
    int page_app, page_rail, page_step; /* step: it came from the title before it, in the same carousel */
    int prev_app, prev_rail;     /* the page that left, fading out */
    float page_a, page_leave, prev_vis; /* the page coming in; the page on show leaving while the next one loads */
    float skel_a;                /* placeholders for the text, while the next page takes a while */
    int want_app, want_rail;     /* the page the Top Shelf wants next, since want_at */
    Uint32 want_at;
    Pic pic_under, pic_top;      /* the picture on show, and the next one fading in over it */
    float pic_a;
    Tex *pic_held[2];
    /* The wallpaper (wallpaper.c): the owner's picture, behind apps with no artwork. Its path on the service
     * ("": none), one for each picture; its texture, loaded when a page wants it (state: 0 idle, 1 loading, 2 ready,
     * 3 failed; gen: bumps with the path, so a picture on its way for another is dropped); req: how many times the
     * service was asked about it or told to remove it (an answer to an older one is dropped). */
    char wall_path[40];
    Tex *wall_tex;
    int wall_state, wall_gen, wall_req;
    /* It may be one photo after another from an Immich album, which the service brings: the album's name ("": it has
     * none), how often in minutes (15, 60, else every day), and Next Picture's request on its way (0: none) */
    int wall_from_album, wall_minutes, wall_next, wall_nexts;
    char wall_album[256];
    /* ...and behind the apps below the first row: how far it's in there (0 on the first row, 1 below it), and
     * the picture before it, which stays there until the next has covered it, or fades out if none comes */
    float grid_wall, grid_old_a;
    Tex *grid_old;
    int artless_trending;        /* Settings: with a wallpaper, apps with no artwork show what's trending instead */

    /* App Switcher (Recents, like tvOS): the running apps as big cards over the
     * blurred home screen, most recent first */
    struct {
        int open, n, index, loading, failed, close_all; /* close_all: focus is on Close All */
        float t, tv;                 /* 0 closed .. 1 open */
        int zooming;                 /* OK: the card grows to fill the screen while the app opens */
        float zoom, zoomv;
        Uint32 zoom_at, empty_at;    /* empty_at: the last card went; close soon after */
        struct {
            char id[ID_LEN];
            Tex *name;
            int nw, nh;
            float x, xv;             /* offset from the centre, in cards */
            float s, sv;             /* focus */
            float fly, flyv;         /* closing: it flies up and away */
            int flying;
        } c[MAX_RUNNING];
    } recents;

    /* Continue Watching from every account (watching.c): cards in Recents' place, whose springs and names are
     * recents.c's, with the id of the app that plays each */
    struct {
        int on, connected, moved;    /* on: the cards are titles; moved: the focus has, since it opened */
        int again;                   /* its last answer was of someone not in use: asked for again once it's known who is */
        int asked, pics;             /* the last question's number, and the pictures' */
        struct {
            char id[64], name[200], path[48];
            int source, movie, season, episode, remaining;
            float progress, pic_a;
            Tex *pic, *meta, *hint;
            int pic_state;           /* 0 idle, 1 loading, 2 ready, 3 there's none */
            int worded, mw, mh, hw, hh;
        } it[MAX_WATCH];
        Uint32 greet;                /* opened by itself, at this time: it goes by itself if there's nothing to show */
    } watch;

    /* The household (people.c): none, or two and more */
    struct {
        char now[16], pick[16], open[16]; /* whose sign-ins are in use; the one picked, till the service has them in place; whose sheet it is */
        int n, turn;                 /* turn: bumps with whoever's in use: an answer to a question from before isn't theirs */
        int mine;                    /* their settings and layout were last asked for: an answer to an earlier question isn't taken */
        int asked, busy, again;      /* the last question's number; a change is on its way; ask again after it */
        struct {
            char id[16], name[120];
            int color;
            Tex *tex, *big, *letter, *initial; /* the name in the top bar, and under a large picture; the picture's letter, small and large */
            int w, h, bw, bh, lw, lh, iw, ih;
            float s, sv;             /* focus, in "Who's Watching?" */
        } who[PEOPLE_MAX];
        /* "Who's Watching?" in Recents' place (S.recents), once each time the TV comes on: the service numbers those times
         * (asks), and this is the last one answered here (answered) */
        int choosing, index, asks, answered;
        int no_choice;               /* Settings: it doesn't ask (prefs chooseProfile, on unless false) */
        float add_s, add_v;          /* Add Profile's focus there */
        Uint32 told_until;           /* after a switch the top bar says the name, until then */
        float told, told_v;
        int told_what;               /* what it says: the name, or (1) what OK opens there */
    } people;

    struct {
        int open, index, n, tw, th;
        char heading[192]; /* spoken once on entering a page */
        int locked;           /* setup screens: Back doesn't close them */
        Tex *body[SHEET_BODY_LINES];
        int bw[SHEET_BODY_LINES], bh[SHEET_BODY_LINES], nbody;
        int first;            /* first list button on screen: long lists scroll */
        int page, parent, parent_index; /* Settings pages: Back opens the parent at that row */
        int wide;             /* label-and-value rows need the room */
        int code;             /* the code sheet: a code's boxes under its words (origin.c) */
        int split, side, cat, ncat; /* Settings: two panes; side: focus is on the list of pages; cat: the page on show */
        int cat_page[MAX_CATS], cat_icon[MAX_CATS], cat_w[MAX_CATS], cat_h[MAX_CATS];
        Tex *cat_tex[MAX_CATS];
        Tex *ptitle, *psub;   /* the page on show: its name and a line on it */
        int ptw, pth, psw, psh;
        float lx, ly, lw;     /* its rows, where they were last drawn */
        float scroll, scroll_v; /* where the list is drawn from, springing to first */
        float t, tv;          /* morph: 0 = still the button it grew from, 1 = open */
        float fx, fy, fw, fh; /* that button's rect */
        float px, py, pw, ph, pr; /* where the panel was last drawn */
        Tex *title;
        SheetItem it[MAX_SHEET];
    } sheet;

    Tex *clock_tex, *toast_tex;
    int clock_w, clock_h, clock_min, toast_w, toast_h;
    Uint32 toast_until;

    Uint32 ok_down;
    int ok_long;
    int away;           /* we launched another app: its Top Shelf page is made ready while it's in front (ready_home) */
    int service_ok;
    Uint32 none_since; /* since when it has given no apps, 0: it has */
    int setup, elevate_tries, home_asked;
    Uint32 setup_since; /* since when the service is looked for (or waited for to restart), 0: it isn't */
    int onboarded, welcome;  /* the welcome steps are done (/api/status), and the one on show (WELCOME_*) */
    int columns, large_text, high_contrast, strong_focus, show_names;
    int hold_ms, slow_repeat, pointer_speed, pointer_off, hide_hints, spoken, preset;
    int access_pending, welcome_access, preview_look, trial_welcome, home_trial_available;
    char design_request[40], trial_id[96];
    Uint32 trial_end, speak_due;
    int reduce_motion, reduce_transparency; /* Settings -> Accessibility (tvOS's names) */
    int clock24, orbit_off, vivid_covers;    /* Settings: 24-hour clock, no pixel shift, brand-colour covers */
    int shelf_still;                         /* Settings: the Top Shelf doesn't turn pages by itself */
    int shelf_details;                       /* Settings: original hint, metadata, or metadata and synopsis */
    int icon_look;                           /* Settings: how app tiles look (LOOK_*) */
    int icon_tint;                           /* ...and the colour Tinted gives them (TINTS) */
    int click_x;                             /* where the pointer last clicked (-1: the keys' OK) */
    int at_page, at_index, at_parent_index;  /* the Settings row an action came from */
    int last_unknown_key;                    /* Settings -> About: what a remote sent that Home+ ignores */
    char svc_version[24];                    /* from /api/status */
    int svc_elevated;
    /* the languages Home+ has (/api/language): English and each file's, under its own name, drafts marked; and the one
     * picked in Settings ("auto": the TV's) */
    struct { char tag[16], name[64]; int draft; } languages[MAX_LANGUAGES];
    int nlanguages;
    char language_picked[16];
    char language_offer_tag[16], language_offer_name[64]; /* a draft matching the TV's language, offered once */
    int language_offer_done; /* answered in this run */
    int ptr_press, ptr_dismiss;             /* the pointer's OK went down on something / outside a sheet */
    /* Which input is in charge. The remote's keys take over from the pointer: then the
     * pointer doesn't move focus, and its click (what OK sends while the cursor shows)
     * presses what the keys focused. Moving the pointer clearly hands it back. */
    int ptr_mode;
    int ptr_entry; /* wait for deliberate motion after a D-pad entry */
    Uint32 ptr_entry_at; /* ...and when that entry began (SDL ticks) */
    int cursor_up; /* the Magic Remote's pointer is on screen */
    int ptr_ax, ptr_ay; /* where the pointer was when the keys took over, -1: not seen yet */
    Uint32 updates_poll;
    int updates_automatic;
    Uint32 setup_retry;
    Uint32 next_retry;
    Uint32 asked_all_at; /* when request_data() last asked for all of it */
    int logged_keys;
    /* OLED protection: idle stages, fades, pixel orbit */
    Uint32 last_input;
    int rest_asked;                   /* the service waits to be told that nobody's at the remote (rest_tell) */
    Uint32 drawn_at;                  /* when the last frame was drawn */
    int idle_stage, swallow_up, offscreen, orbit_k; /* offscreen: another app is in front */
    Uint32 hidden_at;       /* when it went offscreen */
    int settle;             /* back from offscreen: the next frame moves every animation to its end */
    Uint32 back_at;         /* ...and when it came back: the home screen comes into focus from it (BACK_MS) */
    int wl_fd;              /* Wayland socket the idle wait sleeps on, -1 = SDL's own wait */
    Uint32 keys_until;      /* a key went down lately, or SAM's bringing Home+ back: keep pumping so SDL makes its
                             * repeats (finishes the relaunch) */
    float dim, black;
    /* motion: the focused element sways briefly and its highlight follows a moving light */
    float sway_t;           /* seconds since focus last moved */
    int focus_key;          /* changes whenever focus moves */
    int tick_armed; /* an arrow key was pressed: a focus change it causes ticks */
    float ptr_x, ptr_y;     /* light direction from the Magic Remote pointer */
    Uint32 ptr_at;          /* when the pointer last moved */
    float light_x, light_y; /* light for focused glass and rims this frame */
    float toast_t, toast_v; /* toast rising in */
    struct {                /* a closed sheet's glass shrinking back into its button */
        int on;
        float t, tv, fx, fy, fw, fh, px, py, pw, ph, pr;
    } ghost;
    Tex *heading_tex, *sub_tex, *sub_first_tex, *sheet_big;
    Tex *sheet_qr; /* sign-in: the service's QR code, scanned with a phone */
    Tex *chevron;  /* above the dock: Up leads into Continue Watching */
    struct { /* the Control Center */
        int tab, on_tabs;            /* the tab on show (CC_PEOPLE...), and whether the focus is on the tabs */
        float tab_p, tab_pv, tab_s, tab_sv; /* the plate under it: where it is, and its focus */
        int open, index, ninputs;    /* index: the focused control (n: the + slot, n + 1: Reset, while editing) */
        float t, tv;
        CCItem it[MAX_CC];
        int n, plus_col, plus_row;   /* the + slot's place (row -1: no room) */
        Tex *glyph[ICON_COUNT], *glyph_big[ICON_COUNT]; /* glyphs, at 64 px, and at 128 for Large */
        float plus_s, plus_v, reset_s, reset_v; /* while editing: the + slot's and Reset's focus */
        struct { char id[24], title[96], group[64], sizes[4]; int available, placed, pinned, icon; } cat[MAX_CAT];
        int ncat;
        struct { char app[ID_LEN], name[120]; int plugged; } inputs[12];
        struct { char id[32], name[96]; } modes[24]; /* the picture modes this input offers now */
        int nmodes, mode, marquee;   /* mode: the one on (-1 unknown); marquee: a long value is scrolling */
        Uint32 focus_at;             /* when the focused control got focus: its long value scrolls from then */
        int asked, shown;            /* requests to /api/control so far, each with its number, and the newest one answered: an older answer is dropped */
        int posted;                  /* the last of them that asked the TV to do something (cc_post) */
        int owed;                    /* one before it was answered while it's on its way: its answer may be from before that one was done (cc_answered) */
        int ran, ran_by;             /* the control whose `run` is on its way (-1 none), and that request's number */
        int to_network;              /* just opened: the focus goes to Wi-Fi once the list is in */
        int from_row;                /* a key opened it with the focus below the first row, where the clock isn't on screen: closed, that tile has it again */
        /* editing, like iOS 18's: picked is the control being moved (-1 none) */
        int editing, picked;
        int edited;                  /* how many had been asked as the list on show was last saved (cc_save): only one asked since has the list as it is */
        Tex *edit_hint, *move_hint, *no_room, *reset;
        int ehw, ehh, mhw, mhh, nrw, nrh, rsw, rsh;
        Tex *problem;                /* what went wrong (no room for one), under the grid until the focus moves or something changes */
        int prw, prh;
        /* a list control (Picture, Inputs) opens its list in the Control Center's place */
        int list, list_kind, list_index, list_n, list_first; /* kind: the one on show (or fading out) */
        int list_only;               /* opened by the Input key on the inputs alone: Back closes them */
        float list_t, list_v;
        Tex *list_title, *list_row[24], *list_val[24];
        /* list 3, the gallery (iOS 18's Add a Control): what this TV has that isn't placed, as round
         * buttons with their names, in groups */
        int gal_cat[MAX_CAT], gal_n, gal_nhead;
        float gal_x[MAX_CAT], gal_y[MAX_CAT], gal_hy[6], gal_h;
        Tex *gal_label[MAX_CAT][2], *gal_head[6]; /* a name too long for one line takes two, as iOS's */
        int gal_lw[MAX_CAT][2], gal_lh[MAX_CAT][2], gal_hw[6], gal_hh[6];
        int ltw, lth, lrw[24], lrh[24], lvw[24], lvh[24];
    } cc;
    float chevron_a;
    int sheet_qr_s, qr_gen;
    int sheet_big_w, sheet_big_h;
    int hw, hh, sw, sh, sfw, sfh;
    float special_s, special_v; /* focus animation of the "Hidden" tile */
} State;

extern State S;

static const char *const SRC_ID[SRC_COUNT] = { "", "stremio", "jellyfin", "plex", "emby" };
static const char *const SRC_NAME[SRC_COUNT] = { "", "Stremio", "Jellyfin", "Plex", "Emby" };

/* what the Control Center over another app can ask Home+ to open */
enum { OPEN_SETTINGS = 1, OPEN_RECENTS, OPEN_ACCESSIBILITY, OPEN_GENERAL, OPEN_ACCOUNTS, OPEN_ABOUT, OPEN_UPDATES, OPEN_DESIGN,
       OPEN_DISPLAY };

/* OK on a card: an app can't be sent to its title, so a toast over it says where the title is (its name, the app's) */
#define CONTINUE_HINT TN("\xE2\x80\x9C%s\xE2\x80\x9D is in %s\xE2\x80\x99s Continue Watching")

/* Tinted's colours on their row in App Tiles: swatch i's centre, the row's right end like a value's */
#define SWATCH_D 34

/* ------------------------------------------------------------------ input */

/* LG's own key numbers: SDL_WEBOS_SCANCODE_* in LG's SDL_webOS.h, which the vendored
 * 2.0.14 headers don't have. Like the arrows they arrive in keysym.sym (Back is sym=482).
 * Settings and Input never showed up in the key log on the C3: webOS opens its own menus. */
enum {
    WEBOS_KEY_BACK = 482,
    WEBOS_KEY_CURSOR_SHOW = 484, /* the Magic Remote pointer woke up / went to sleep: not presses */
    WEBOS_KEY_CURSOR_HIDE = 485,
    WEBOS_KEY_RED = 486,
    WEBOS_KEY_GREEN = 487,
    WEBOS_KEY_YELLOW = 488,
    WEBOS_KEY_BLUE = 489
};

static inline float approach(float *v, float target, float speed, float dt, int *moving)
{
    if (*v == target) return *v;
    float d = target - *v;
    if (fabsf(d) < 0.0005f) {
        *v = target;
        return *v;
    }
    *v += d * (1.0f - expf(-speed * dt));
    *moving = 1;
    return *v;
}

/* Spring toward target, parametrised like SwiftUI's: response is the period in
 * seconds, damping 1 settles without overshoot, below 1 bounces a little. */
static inline void spring(float *x, float *v, float target, float response, float damping, float dt, int *moving)
{
    if (*x == target && *v == 0) return;
    if (S.reduce_motion && damping < 1) damping = 1; /* Reduce Motion: settle without overshoot */
    float k = 2 * (float)M_PI / response, c = 4 * (float)M_PI * damping / response;
    k *= k;
    int n = (int)ceilf(dt * 240);
    if (n < 1) n = 1;
    float h = dt / n;
    for (int i = 0; i < n; i++) {
        *v += (-k * (*x - target) - c * *v) * h;
        *x += *v * h;
    }
    /* there, or as near as a float so large gets: with the home screen scrolled 500 px its steps are too coarse for half a
     * thousandth, and it would move, and Home+ draw, for good */
    float near = fmaxf(0.0005f, 4e-6f * fabsf(target));
    if (fabsf(*x - target) < near && fabsf(*v) < 10 * near) {
        *x = target;
        *v = 0;
        return;
    }
    *moving = 1;
}

static inline void tex_free(Tex **t) { r_tex_free(t); }

static inline float smooth01(float a, float b, float x)
{
    float t = (x - a) / (b - a);
    t = t < 0 ? 0 : t > 1 ? 1 : t;
    return t * t * (3 - 2 * t);
}

/* main.c */
void request_data(void);
void open_asked(int what);
int update(float dt);

/* util.c */
void log_remote(const char *fmt, ...);
void toast(const char *text, int ms);
int toast_on(void);
int text_fmt(char *buf, size_t cap, const char *fmt, ...) __attribute__((format(printf, 3, 4)));
void text_truncate_chars(const char *src, char *dst, size_t cap, int max_chars);
void append(char *dst, size_t cap, const char *src);
void copy_id(char *dst, const char *src);
void first_letter(const char *name, char *out, size_t cap); /* a capital, where there is one */
int name_cmp(const char *a, const char *b); /* names in alphabetical order, whatever their case and accents */
int parse_hex(const char *s, Uint8 out[3]);
const char *jstr(cJSON *o, const char *k);
double jnum(cJSON *o, const char *k);
App *item_app(int item);
int contains_ci(const char *hay, const char *needle);
int media_source(const App *a); /* by name, or Homebrew Channel's other Jellyfin and Plex apps (CLIENTS) */
void short_title(const App *a, char *out, size_t cap);
int is_hidden(const char *id);
void app_color(const App *a, Uint8 *r, Uint8 *g, Uint8 *b);
int keep_in_view(int first, int i, int visible, int n, int margin);

/* icon.c: an icon's tile worked out from its pixels, off the main thread (a network worker does it as the
 * icon arrives: net_prepare); one block, freed whole */
enum { COVER_W = 160, COVER_H = 90 };
typedef struct {
    float ink_ref, ink_span, logo_w, logo_h, logo_r;
    float logo_lum; /* a bare logo's own luminance, 0 to 1 */
    int ink_tint, fullbleed, has_cover, cw, ch;
    Uint8 col[3];
    unsigned char *crop; /* the logo, cut out: cw x ch RGBA */
    float *cover;        /* the cover, blurred, before icon_cover shades it: COVER_W x COVER_H x 3 */
} IconPrep;
IconPrep *icon_prepare(const unsigned char *px, int w, int h);
int icon_keeps_color(const IconPrep *ip, const Uint8 col[3]);
void icon_cover(const IconPrep *ip, int vivid, unsigned char *out);
void cover_blur(float *f, float *scratch);

/* tiles.c */
void icon_apply(App *a, const IconPrep *ip);
void make_logo(App *a, const unsigned char *px, int w, int h);
void prepare_icon(Result *r);

/* draw.c */
int app_shown(int i);
void update_clock(void);
void home_texts(void);
void draw_text(Tex *t, int w, int h, float x, float y, Uint8 a);
void sway(float *dx, float *dy);
void glass(const Glass *g);
void glass_shadow(float x, float y, float w, float h, float radius, float blur, float dy, float alpha);
void panel(int backdrop, float x, float y, float w, float h, float radius, float legible, float focus, float alpha);
void ensure_big(App *a);
void draw_skeleton(float x, float y, float w, float h, float radius, float alpha);
void draw_scrims(Uint8 alpha);
void draw_big_tile(App *a, float x, float y, float w, float h, float radius, Uint8 alpha, int shadow, int backdrop, float on_blur);
void draw_marquee(Tex *t, int tw, int th, float x, float y, float room, Uint8 c, Uint8 a, Uint32 since);
int render(float dt, const char *shot);

void preview_tile(int index, int look, float x, float y, float w, float h, Uint8 alpha);

/* design.c */
int design_key(SDL_Keycode k);
int design_hit(int mx, int my, int apply);
int design_tick(void);
void design_speech(char *line, size_t cap, int entering);
int design_open(const char *what);
int design_draw(void);
int design_hint(float x, float y, Uint8 alpha);
void design_page(int page, int index);
void design_try(int index);
void design_clear(void);
const char *category_name(int c);

/* access.c */
void access_page(int page, int index);
void access_change(Action act, int arg, int dir);
void access_read(cJSON *o);
void access_speak(void);
void access_speak_reset(void);
const char *preset_name(int i);

/* sheet.c */
void sheet_close(void);
void sheet_dismiss(void);
void sheet_open(const char *title);
void sheet_add(const char *label, Action act, int arg, int destructive);
void sheet_add_w(const char *label, Action act, int arg, int destructive, int max_w);
void sheet_add_choice(const char *label, Action act, int arg, const char *id, int on);
void sheet_add_app(const char *label, Action act, const char *id, int destructive);
void sheet_body(const char *text);
int sheet_footer(void);
float sheet_head(void);
int sheet_rows(int nfoot);
float split_list_top(void);
int split_rows(void);
float split_row_y(int i);
float split_height(int i);
void draw_sheet_button(const SheetItem *it, int focused, float bx, float y, float bw, float k, Uint8 ca);
void draw_sheet(void);
void draw_ghost(void);

/* recents.c */
void sw_reset(void);
void sw_open(void);
void sw_open_empty(void); /* its cards still to come */
void sw_fill(const char *json);
void sw_ok(void);
void sw_update(float dt, int *anim);
void sw_key(SDL_Keycode k);
void draw_switcher(void);

/* watching.c: what recents.c does for apps, for titles */
void watch_open(void);
void watch_greet(void); /* after a profile is chosen: their titles, or the home screen if they have none */
void watch_again(void);
void watch_answer(Result *r);
void watch_picture(Result *r);
void watch_clear(void);
void watch_update(float dt, int *anim);
void watch_key(SDL_Keycode k);
void watch_ok(void);
const char *watch_says(void);
float watch_place(int i);
int watch_at(int mx, int my);
void draw_watching(float t);
void watch_turned(void);

/* people.c */
int people_on(void); /* there's more than one */
const char *people_name(void);
void people_read(const cJSON *o);
void people_changed(void);
void people_use(const char *id);
void prefs_ask(void);  /* this person's settings, */
void layout_ask(void); /* and their apps */
void people_answer(Result *r);
void on_people(Result *r);
void people_row(void);
void people_page(int page, int index);
void people_action(Action act, int arg, const char *id);
void people_picture(int i, float cx, float cy, float d, Uint8 a);
int people_index(void); /* who's in use, among S.people.who; -1: it's one person's TV */
void people_add(void);
void people_tell(void);
float people_told(void);
Tex *people_told_name(int *w, int *h);
void choose_ask(void);
void choose_done(void);
void choose_update(float dt, int *anim);
void choose_key(SDL_Keycode k);
void choose_ok(void);
int choose_at(int mx, int my);
const char *choose_says(void);
void draw_choosing(float t);

/* cc.c */
void cc_texts(CCItem *c, const char *title, const char *value);
void cc_text_size(void);
/* what a request to /api/control is for: how things are, the same with nothing on screen asking (a failure isn't said),
 * or something the TV is to do */
enum { CC_LOOK, CC_QUIET, CC_DO };
int parse_control(const char *json, int asked);
void parse_system(const char *json);
float cc_grid_x(void);
float cc_grid_y(void);
void cc_pack(void);
int cc_placed(void);
int cc_fit(int i, const char *sizes, int need);
int cc_rect(int i, float *x, float *y, float *w, float *h);
void cc_pointer_coords(float *x, float *y);
int cc_find(const char *id);
void cc_problem(const char *text);
void cc_post(const char *body);
void cc_ask(int why);
void cc_answered(int number, int own);
void cc_open(void);
void cc_close(void);
void cc_save(void);
void cc_move(int dx, int dy);
float cc_dim(void);
void cc_long_press(void);
void cc_add(int cat);
void cc_resize(int units);
void cc_remove(void);
void cc_activate(void);
void cc_tab(int tab);
void cc_tabs_key(SDL_Keycode k);
int cc_tab_at(int mx, int my);
Tex *cc_glyph(int icon, int big);
/* inputs.c */
void inputs_rebuild(void);
int input_rect(int i, float *x, float *y, float *w, float *h);
int input_nearest(float cx);
int input_at(int mx, int my);
int input_last_shown(void);
void input_show(int i);
void inputs_update(float dt, int *anim, float on, float resp, float damp);
void inputs_open(void);
void draw_inputs(float alpha, int backdrop);
int cc_warm(void);
int settings_warm(void);
void draw_control_center(void);
void settings_key(void);
void input_key(void);

/* cc_list.c */
void cc_list_texts(void);
void cc_list_open(int which);
void cc_list_key(SDL_Keycode k);
void cc_list_ok(void);
int cc_list_pointer(float mx, float my, int apply);
void draw_cc_list(float a);
void draw_cc_gallery(float a);

/* shelf.c */
void pic_hold(Pic *p, Tex **tex);
int pic_rail(int i);
int shelf_wants_wall(void);
void rail_focus(int i);
App *shelf_app(void);
int want_source(void);
int rail_for(const App *a);
void featured_request(App *a);
void rail_request(int src);
void rail_clear(void);
void parse_continue(const char *json, int src);
void parse_featured(const char *json, App *a);
int is_recs_hidden(const char *id);
void recs_parse(cJSON *prefs);
void recs_toggle(App *a);
int rail_active(void);
int rail_ready(int i);
int carousel_coming(const App *a);
void pics_wait(void);
void shelf_load(void);
void shelf_set_details(int mode);
void shelf_language(void);
int shelf_jump(void);
int shelf_complete(void);
void update_page(float dt, int *anim);
void draw_shelf_art(Uint8 alpha, int backdrop);
void draw_shelf_content(Uint8 alpha, int backdrop);

/* apps.c */
void rebuild_items(void);
void rebuild_items_keep(void);
void save_layout(void);
void sort_apps(void); /* by name, once: Move and what's installed later change the order as before */
void parse_layout(const char *json);
void apps_ask(void);
int parse_apps(const char *json, int asked);
void request_icons(void);
void launch_app(const char *id, const char *params, const char *hint);
void launch_recommendation(const char *id, const char *recommendation_id, const char *hint);
void launch(const char *id, const char *hint);
void resume_title(const App *a, const char *id, int from_start);
void close_apps(const char *id);
App *app_by_id(const char *id);
void open_app_sheet(void);
void open_card_sheet(void);
void open_at_title(const App *a, const char *name);
void open_hidden_sheet(void);
void move_item_to(int to);
int apps_loading(void);

/* setup.c */
void setup_check(void);
void setup_set(int state);
void set_home_mode(const char *mode, int asked);
Uint32 waited(Uint32 *since);
void on_status(Result *r);
void on_awake(void);
void on_elevate(Result *r);
void setup_retry_now(void);
void setup_again(void);
void welcome_page(int index);
void welcome_next(void);
void welcome_finish(void);

/* accounts.c */
void accounts_ask(void);
void accounts_read(const cJSON *o);
void accounts_rows(void);
void on_accounts(Result *r);
void signin_start(const char *path, int tag, int src);
void signin_poll(Uint32 now);
void on_media_signin(Result *r);
void on_trakt_signin(Result *r);
void on_youtube_signin(Result *r);
void on_keys(Result *r);
void on_keys_status(Result *r);
void keys_close(void);
int source_installed(int src);
int stremio_installed(void);

/* settings.c */
void settings_page(int page, int index);
void settings_row(const char *label, const char *value, Action act, int arg, int chevron, int destructive);
void settings_line(const char *label, const char *value, Action act, int arg, int chevron, const char *desc);
int settings_steps(Action act);
int settings_keydown(SDL_Keycode k);
void settings_enter(void);
int settings_pointer(int mx, int my, int apply);
void settings_again(void);
float swatch_x(float bx, float bw, int i);
int swatch_at(float mx);
void icon_tint_set(int i);
void open_settings_sheet(void);

/* updates.c */
void updates_tick(void);
void updates_changed(void);
void updates_open(int check);
void updates_result(Result *r);
void updates_action(Action act, int arg);
void updates_keep(void);
void updates_channel(const char *id);

/* language.c */
void language_ask(void);
void on_language(Result *r);
void language_use(const char *tag);
const char *language_name(const char *tag);
void language_list(void);
void language_pick(const char *tag);
void language_offer_fill(void);
void language_offer_answer(int use);
void language_tick(void);

/* actions.c */
void run_action(Action act, int arg, const char *id);

/* origin.c */
#define CODE_BOX_H 124 /* the code sheet: a digit's box, and the row of keys under the boxes */
int is_stremio_origin(const App *a);
void origin_offer(const char *id);
void origin_pair(const char *title);
void origin_back(void);
int origin_key(SDL_Keycode k, int digit);
void origin_type(void);
void origin_cancel(void);
void origin_forget(void);
void on_origin(Result *r);
void draw_code(float px, float pw, float y, Uint8 ca);
void draw_keypad(float bx, float y, float bw, int focused, Uint8 a);
int keypad_at(float mx);

/* wallpaper.c */
int wall_for(const App *a);
int wall_wanted(void);
void wall_set(const char *path);
void wall_album(cJSON *name);
const char *wall_every(void);
void wall_ask(void);
void wall_load(void);
void wall_release(int keep);
int wall_picture(Result *r);
void wall_grid_tick(float dt, int *anim);
int wall_grid_covers(void);
void draw_wall_grid(int backdrop);
void on_wallpaper(Result *r);
void on_wall_next(Result *r);
void wall_action(int arg);

/* input.c */
float top_w(void);
float top_x(void);
void enter_top(int col);
int top_down_tile(void);
float grid_y(int i);
void grid_scroll_tick(float dt, int *anim);
void focus_rect(float *x, float *y, float *w, float *h);
int focus_tick(void);
float focus_x(void);
void move_focus(int dx, int dy);
int is_back(SDL_Keycode k);
void keys_take_over(void);
void pointer_home(void);
void pointer_visibility_changed(SDL_bool visible);
int pointer_moved(int mx, int my);
int pointer_click(int mx, int my);
void on_key_down(SDL_KeyboardEvent *e);
void ok_release(void);
void on_key_up(SDL_KeyboardEvent *e);
int sheet_button_at(int mx, int my, int *outside);
int pointer_at(int mx, int my, int apply);
void to_logical(int *x, int *y);

/* idle.c */
void start_idle_wait(void);
int wait_event(SDL_Event *e, int timeout_ms, int drew);
int next_wake_ms(void);
void rest_tell(void);
void ready_home(void);
void go_offscreen(void);
void come_back(void);
void hidden_idle(Uint32 now);
int wake(int key);

/* shaders.c */
int shaders_save(void); /* 0: there's nothing to save */

/* results.c */
int handle_result(Result *r); /* 1 when it may change what's on screen */
Tex *result_tex(Result *r);

/* perf.c */
enum { PROBE_ART, PROBE_SCREEN, PROBE_SCENE, PROBE_BACKDROP, PROBE_OVERLAYS, PROBE_N }; /* a frame's parts */
void perf_check(void);
void perf_key(Uint32 timestamp);
Uint64 perf_clock(void);
void perf_answer(int tag, Uint64 since);
void perf_begin(float dt);
void perf_updated(void);
void perf_probe(int part);
void perf_drawn(void);
void perf_end(void);
void perf_rest(void);
void perf_window(const SDL_Event *e);
void perf_back(void);
void perf_memory(const char *when);

#endif

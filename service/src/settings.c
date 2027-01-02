/* Home+ native service: Settings over other apps.
 * The pages, rows, choices and wording are native/src/settings.c's. */
#include "settings.h"

#include <ctype.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>

#include "immich.h"
#include "inputs.h"
#include "js.h"
#include "lang.h"
#include "service.h"
#include "util.h"

static const int DIM[] = { 1, 2, 5, 10, -1 };
static const int OFF[] = { 5, 10, 20, 30, 60, -1 };
static const int NEW_PICTURE[] = { 15, 60, IMMICH_DAY };
#define NDIM ((int)(sizeof DIM / sizeof DIM[0]))
#define NOFF ((int)(sizeof OFF / sizeof OFF[0]))
#define NNEW_PICTURE ((int)(sizeof NEW_PICTURE / sizeof NEW_PICTURE[0]))
#define DIM_DEFAULT 2
#define OFF_DEFAULT 10

static const struct { const char *id; const char *label; } DETAILS[] = {
    { "off",     tn("Off") },
    { "compact", tn("Compact") },
    { "full",    tn("Full") }
};
#define NDETAILS ((int)(sizeof DETAILS / sizeof DETAILS[0]))

static const struct { const char *id; const char *label; const char *desc; } LOOKS[] = {
    { "default", tn("Default"), tn("Each app’s own colours.") },
    { "dark",    tn("Dark"),    tn("Each logo on a dark tile.") },
    { "clear",   tn("Clear"),   tn("Frosted glass, with white logos.") },
    { "tinted",  tn("Tinted"),  tn("Glass in a colour, with the logo in a pale tint of it.") }
};
#define NLOOKS ((int)(sizeof LOOKS / sizeof LOOKS[0]))

static const struct { const char *name; const char *hex; } TINTS[] = {
    { tn("Red"),      "#ff453a" },
    { tn("Orange"),   "#ff9f0a" },
    { tn("Yellow"),   "#ffd60a" },
    { tn("Green"),    "#30d158" },
    { tn("Teal"),     "#40c8e0" },
    { tn("Blue"),     "#0a84ff" },
    { tn("Indigo"),   "#5e5ce6" },
    { tn("Purple"),   "#bf5af2" },
    { tn("Pink"),     "#ff375f" },
    { tn("Graphite"), "#8e8e93" }
};
#define NTINTS ((int)(sizeof TINTS / sizeof TINTS[0]))
#define TINT_DEFAULT "Indigo"

#define APPS_MS 60000
#define STREMIO_ORIGIN "tv.stremioorigin.app"

/* Other apps for Jellyfin and Plex, whose names don't say so (native/src/util.c: CLIENTS). */
static const struct { const char *id; const char *src; } CLIENTS[] = {
    { "org.litefin.app",   "jellyfin" },
    { "org.moonfin.webos", "jellyfin" },
    { "com.breezyfin.app", "jellyfin" },
    { "com.ocenfin.app",   "jellyfin" },
    { "com.sostk.nativejelly", "jellyfin" },
    { "com.beb.plxnative", "plex" }
};
#define NCLIENTS ((int)(sizeof CLIENTS / sizeof CLIENTS[0]))

enum {
    INST_STREMIO        = 1 << 0,
    INST_STREMIO_ORIGIN = 1 << 1,
    INST_JELLYFIN       = 1 << 2,
    INST_PLEX           = 1 << 3,
    INST_EMBY           = 1 << 4,
    INST_YOUTUBE        = 1 << 5
};

struct Settings {
    int refcount;
    int alive;
    SettingsOpts opts;
    char version[64];

    /* 60s cache of apps + tvApps, invalidated when lang_tag() changes. */
    int cache_valid;
    int64_t cache_at;
    char cache_lang[16];
    unsigned int cache_installed;
    cJSON *cache_tv;
};

/* ------------------------------------------------------------------ helpers */

static void st_ref(Settings *st)
{
    if (st) st->refcount++;
}

static void st_unref(Settings *st)
{
    if (!st) return;
    if (--st->refcount > 0) return;
    cJSON_Delete(st->cache_tv);
    free(st);
}

static unsigned int app_source_bit(const char *id, const char *title)
{
    if (!id) id = "";
    if (!title) title = "";
    for (int i = 0; i < NCLIENTS; i++) {
        if (strcmp(CLIENTS[i].id, id) == 0) {
            if (strcmp(CLIENTS[i].src, "jellyfin") == 0) return INST_JELLYFIN;
            if (strcmp(CLIENTS[i].src, "plex") == 0) return INST_PLEX;
        }
    }
    if (strcmp(id, "youtube.leanback.v4") == 0) return INST_YOUTUBE;
    if (contains_ci(id, "stremio") || contains_ci(title, "stremio")) return INST_STREMIO;
    if (contains_ci(id, "jellyfin") || contains_ci(title, "jellyfin")) return INST_JELLYFIN;
    if (contains_ci(id, "plex") || contains_ci(title, "plex") || strcmp(id, "cdp-30") == 0) return INST_PLEX;
    if (contains_ci(id, "emby") || contains_ci(title, "emby")) return INST_EMBY;
    return 0;
}

static unsigned int compute_installed(const cJSON *apps)
{
    unsigned int mask = 0;
    if (!cJSON_IsArray(apps)) return 0;
    const cJSON *a = NULL;
    cJSON_ArrayForEach(a, apps) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "id"));
        const char *title = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "title"));
        mask |= app_source_bit(id, title);
        if (id && strcmp(id, STREMIO_ORIGIN) == 0) mask |= INST_STREMIO_ORIGIN;
    }
    return mask;
}

static int along_int(const int *list, int n, int cur, int dir)
{
    int idx = n;
    for (int i = 0; i < n; i++) {
        if (list[i] == cur) { idx = i; break; }
    }
    return list[(idx + (dir < 0 ? n - 1 : 1)) % n];
}

static const char *along_details(const char *cur, int dir)
{
    int idx = NDETAILS;
    for (int i = 0; i < NDETAILS; i++) {
        if (cur && strcmp(DETAILS[i].id, cur) == 0) { idx = i; break; }
    }
    return DETAILS[(idx + (dir < 0 ? NDETAILS - 1 : 1)) % NDETAILS].id;
}

static char *fmt_minutes(int v, int dflt)
{
    if (v < 0) return strdup(tr("Never"));
    return lang_fmt_dup(tr("%d min"), v > 0 ? v : dflt);
}

static int json_bool(const cJSON *obj, const char *key, int dflt) /* obj.key !== false, or !!obj.key */
{
    const cJSON *v = js_get(obj, key);
    return dflt ? !cJSON_IsFalse(v) : js_yes(v);
}

static int json_int(const cJSON *obj, const char *key, int dflt)
{
    if (!obj) return dflt;
    const cJSON *v = cJSON_GetObjectItemCaseSensitive(obj, key);
    if (!v || !cJSON_IsNumber(v)) return dflt;
    return v->valueint;
}

static const char *json_str(const cJSON *obj, const char *key, const char *dflt)
{
    if (!obj) return dflt;
    const char *s = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(obj, key));
    return s ? s : dflt;
}

static int has_album(const Settings *st)
{
    return st->opts.wallpaper_album && st->opts.wallpaper_album(st->opts.ctx);
}

/* ------------------------------------------------------------------ row / page builders */

static cJSON *make_row_step(const char *id, const char *label, const char *value,
                            const char *desc, const char *icon)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "id", id);
    cJSON_AddStringToObject(r, "kind", "step");
    cJSON_AddStringToObject(r, "label", label);
    cJSON_AddStringToObject(r, "value", value ? value : "");
    cJSON_AddStringToObject(r, "desc", desc ? desc : "");
    if (icon) cJSON_AddStringToObject(r, "icon", icon);
    return r;
}

static cJSON *make_row_home(const char *id, const char *label, const char *value,
                            const char *desc, const char *page, const char *icon, int destructive)
{
    cJSON *r = cJSON_CreateObject();
    cJSON_AddStringToObject(r, "id", id);
    cJSON_AddStringToObject(r, "kind", "home");
    cJSON_AddStringToObject(r, "label", label);
    cJSON_AddStringToObject(r, "value", value ? value : "");
    cJSON_AddStringToObject(r, "desc", desc ? desc : "");
    cJSON_AddStringToObject(r, "page", page);
    if (icon) cJSON_AddStringToObject(r, "icon", icon);
    if (destructive) cJSON_AddTrueToObject(r, "destructive");
    return r;
}

static cJSON *make_page(const char *id, const char *name, const char *about,
                        const char *icon, cJSON *rows, const char *body)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", id);
    cJSON_AddStringToObject(p, "name", name);
    cJSON_AddStringToObject(p, "about", about);
    cJSON_AddStringToObject(p, "icon", icon);
    cJSON_AddItemToObject(p, "rows", rows);
    if (body) cJSON_AddStringToObject(p, "body", body);
    return p;
}

static const char *lang_name_for(const cJSON *langs, const char *tag)
{
    if (cJSON_IsArray(langs) && tag) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, langs) {
            const char *t = json_str(it, "tag", "");
            if (strcmp(t, tag) == 0) {
                const char *n = json_str(it, "name", NULL);
                if (n && n[0]) return n;
            }
        }
    }
    return "English";
}

static cJSON *build_language_row(Settings *st)
{
    if (!st->opts.language) return NULL;
    cJSON *l = st->opts.language(st->opts.ctx);
    if (!l || !cJSON_IsObject(l)) {
        cJSON_Delete(l);
        return NULL;
    }
    const cJSON *langs = cJSON_GetObjectItemCaseSensitive(l, "languages");
    if (!cJSON_IsArray(langs) || cJSON_GetArraySize(langs) < 2) {
        cJSON_Delete(l);
        return NULL;
    }
    const char *choice = json_str(l, "choice", "auto");
    const char *active = json_str(l, "language", "en");
    cJSON *row = NULL;
    if (strcmp(choice, "auto") == 0) {
        const char *nm = lang_name_for(langs, active);
        char *desc = lang_fmt_dup(tr("Follows the TV’s language. Now: %s."), nm);
        row = make_row_home("language", tr("Language"), tr("Automatic"), desc ? desc : "", "general", NULL, 0);
        free(desc);
    } else {
        const char *nm = lang_name_for(langs, choice);
        row = make_row_home("language", tr("Language"), nm,
                            tr("Home+ stays in this language, whatever the TV’s is."), "general", NULL, 0);
    }
    cJSON_Delete(l);
    return row;
}

static int find_tint_index(const char *icon_tint)
{
    if (icon_tint && icon_tint[0]) {
        for (int i = 0; i < NTINTS; i++) {
            if (!strcasecmp(TINTS[i].name, icon_tint)) return i;
        }
    }
    for (int i = 0; i < NTINTS; i++) {
        if (strcmp(TINTS[i].name, TINT_DEFAULT) == 0) return i;
    }
    return 0;
}

static int find_look_index(const char *icon_look)
{
    if (icon_look && icon_look[0]) {
        for (int i = 0; i < NLOOKS; i++) {
            if (strcmp(LOOKS[i].id, icon_look) == 0) return i;
        }
    }
    return 0;
}

static int find_details_index(const char *val)
{
    if (val && val[0]) {
        for (int i = 0; i < NDETAILS; i++) {
            if (strcmp(DETAILS[i].id, val) == 0) return i;
        }
    }
    return 2; /* full */
}

static int tmdb_configured(const cJSON *accounts)
{
    return json_bool(accounts ? cJSON_GetObjectItemCaseSensitive(accounts, "tmdb") : NULL, "configured", 0);
}

static cJSON *build_pages(Settings *st, const cJSON *cfg, const cJSON *h,
                          unsigned int installed, const cJSON *tv)
{
    const cJSON *p = cfg ? cJSON_GetObjectItemCaseSensitive(cfg, "prefs") : NULL;
    cJSON *a = st->opts.accounts ? st->opts.accounts(st->opts.ctx) : cJSON_CreateObject();
    cJSON *pages = cJSON_CreateArray();

    /* 1. Remote & Startup */
    {
        cJSON *rows = cJSON_CreateArray();
        const char *mode = json_str(h, "mode", "off");
        int on = strcmp(mode, "off") != 0;
        int chooser = strcmp(mode, "chooser") == 0;
        int startup = json_bool(h, "startupEnabled", 0);
        const cJSON *sk = h ? cJSON_GetObjectItemCaseSensitive(h, "settingsKey") : NULL;
        const cJSON *ik = h ? cJSON_GetObjectItemCaseSensitive(h, "inputKey") : NULL;
        int sk_avail = json_bool(sk, "available", 0);
        int sk_on = json_bool(sk, "on", 0);
        int ik_avail = json_bool(ik, "available", 0);
        int ik_on = json_bool(ik, "on", 0);

        if (chooser) {
            cJSON *r = cJSON_CreateObject();
            cJSON_AddStringToObject(r, "id", "homeButton");
            cJSON_AddStringToObject(r, "kind", "check");
            cJSON_AddStringToObject(r, "label", tr("Home Button"));
            cJSON_AddStringToObject(r, "value", "Home Chooser");
            cJSON_AddStringToObject(r, "desc", tr("Home Chooser manages this button."));
            cJSON_AddTrueToObject(r, "closes");
            cJSON_AddStringToObject(r, "icon", "home");
            cJSON_AddItemToArray(rows, r);
        } else {
            cJSON_AddItemToArray(rows, make_row_home("homeButton", tr("Home Button"),
                                                     on ? "Home+" : tr("LG Home"),
                                                     on ? tr("Home+ also opens when you close an app.")
                                                        : tr("Open Home+ from your apps."),
                                                     "homeButton", "home", 0));
            cJSON_AddItemToArray(rows, make_row_step("startupHome", tr("Open Home+ at Startup"),
                                                     startup ? tr("On") : tr("Off"), "", "power"));
        }

        const char *sk_val = sk_on ? tr("Control Center") : tr("LG Quick Settings");
        cJSON_AddItemToArray(rows, sk_avail
                             ? make_row_step("settingsButton", tr("Settings Button"), sk_val, "", "settings")
                             : make_row_home("settingsButton", tr("Settings Button"), sk_val, "", "remoteAdvanced", "settings", 0));

        const char *ik_val = ik_on ? tr("Home+ Inputs") : tr("LG Input Picker");
        cJSON_AddItemToArray(rows, ik_avail
                             ? make_row_step("inputButton", tr("Input Button"), ik_val, "", "input")
                             : make_row_home("inputButton", tr("Input Button"), ik_val, "", "remoteAdvanced", "input", 0));

        cJSON_AddItemToArray(rows, make_row_home("remoteGuide", tr("Learn Your Remote"), "", "", "remoteGuide", "remote", 0));
        cJSON_AddItemToArray(rows, make_row_home("remoteAdvanced", tr("Advanced Settings"), "", "", "remoteAdvanced", "sliders", 0));

        cJSON_AddItemToArray(pages, make_page("remote", tr("Remote & Startup"),
                                              tr("Choose what your buttons open and how your TV starts."),
                                              "remote", rows, ""));
    }

    /* 2. Display & OLED */
    {
        cJSON *rows = cJSON_CreateArray();
        int dim_raw = json_int(p, "dimMinutes", 0);
        int off_raw = json_int(p, "offMinutes", 0);
        int pixel_shift = json_bool(p, "pixelShift", 1);
        int calm = json_bool(p, "calmColours", 1);
        int shelf_turns = json_bool(p, "shelfTurns", 1);
        int det_idx = find_details_index(json_str(p, "topShelfDetails", NULL));

        char *dim_s = fmt_minutes(dim_raw, DIM_DEFAULT);
        char *off_s = fmt_minutes(off_raw, OFF_DEFAULT);
        cJSON_AddItemToArray(rows, make_row_step("dimAfter", tr("Dim After"), dim_s,
                                                 tr("With no key pressed, all but the focused tile dims."), NULL));
        cJSON_AddItemToArray(rows, make_row_step("offAfter", tr("Turn Off After"), off_s,
                                                 tr("Then the screen fades to black. A key wakes it."), NULL));
        free(dim_s);
        free(off_s);

        cJSON_AddItemToArray(rows, make_row_step("pixelShift", tr("Pixel Shift"),
                                                 pixel_shift ? tr("On") : tr("Off"),
                                                 tr("The picture moves a pixel every minute."), NULL));
        cJSON_AddItemToArray(rows, make_row_step("calmColours", tr("Calm Colours"),
                                                 calm ? tr("On") : tr("Off"),
                                                 tr("Dark app backgrounds, so ambient lights stay calm."), NULL));
        cJSON_AddItemToArray(rows, make_row_step("topShelf", tr("Top Shelf"),
                                                 shelf_turns ? tr("Turns Pages") : tr("Stays Still"),
                                                 tr("A new title every 10 seconds, or only when you ask."), NULL));
        cJSON_AddItemToArray(rows, make_row_step("topShelfDetails", tr("Top Shelf Details"),
                                                 tr(DETAILS[det_idx].label),
                                                 tr("Off: open hint. Compact: genre and rating. Full: synopsis."), NULL));

        /* Its picture comes from a phone, by a QR code on Home+'s own screen, or one after another from an album. With
         * one, and a TMDB key, apps that have no artwork show it or what's trending. */
        int wall = st->opts.wallpaper && st->opts.wallpaper(st->opts.ctx);
        cJSON_AddItemToArray(rows, make_row_home("wallpaper", tr("Wallpaper"), wall ? tr("On") : tr("Off"),
                                                 tr("Your own picture, behind your apps."), "display", NULL, 0));
        if (has_album(st)) {
            int every = immich_minutes(p);
            cJSON_AddItemToArray(rows, make_row_step("wallpaperEvery", tr("New Picture"),
                                                     every == 15 ? tr("Every 15 Minutes") : every == 60 ? tr("Every Hour") : tr("Every Day"),
                                                     tr("Another photo from your Immich album."), NULL));
        }
        if (wall && tmdb_configured(a)) {
            int trending = strcmp(json_str(p, "appsWithoutArtwork", ""), "trending") == 0;
            cJSON_AddItemToArray(rows, make_row_step("appsWithoutArtwork", tr("Apps Without Artwork"),
                                                     trending ? tr("Trending Now") : tr("Wallpaper"),
                                                     tr("Your wallpaper, or what’s trending now from TMDB."), NULL));
        }
        static const char *const modes[] = { tn("Off"), tn("Row"), tn("Tiles"), tn("Both") };
        static const char *const descriptions[] = { tn("No inputs row or extra input tiles."),
            tn("Show Live TV and connected inputs above your apps."),
            tn("Put Live TV and HDMI inputs in the app grid."),
            tn("Show the inputs row and add input tiles to the grid.") };
        int mode = inputs_mode(p);
        cJSON_AddItemToArray(rows, make_row_step("inputsRow", tr("Inputs"), tr(modes[mode]), tr(descriptions[mode]), NULL));

        cJSON_AddItemToArray(pages, make_page("display", tr("Display & OLED"),
                                              tr("Looking after the screen while Home+ is on it."),
                                              "brightness", rows, NULL));
    }

    /* 3. App Tiles */
    {
        cJSON *rows = cJSON_CreateArray();
        int look_idx = find_look_index(json_str(p, "iconLook", NULL));
        int tint_idx = find_tint_index(json_str(p, "iconTint", NULL));

        for (int i = 0; i < NLOOKS; i++) {
            char rid[32];
            snprintf(rid, sizeof rid, "look-%s", LOOKS[i].id);
            cJSON *r = cJSON_CreateObject();
            cJSON_AddStringToObject(r, "id", rid);
            cJSON_AddStringToObject(r, "kind", "check");
            cJSON_AddStringToObject(r, "label", tr(LOOKS[i].label));
            cJSON_AddStringToObject(r, "desc", tr(LOOKS[i].desc));
            cJSON_AddBoolToObject(r, "on", i == look_idx);
            cJSON_AddItemToArray(rows, r);
        }
        if (strcmp(LOOKS[look_idx].id, "tinted") == 0) {
            cJSON *r = cJSON_CreateObject();
            cJSON_AddStringToObject(r, "id", "tint");
            cJSON_AddStringToObject(r, "kind", "tint");
            cJSON_AddStringToObject(r, "label", tr(TINTS[tint_idx].name));
            cJSON_AddStringToObject(r, "desc", tr("Left and Right pick another colour."));
            cJSON *cols = cJSON_CreateArray();
            for (int i = 0; i < NTINTS; i++) cJSON_AddItemToArray(cols, cJSON_CreateString(TINTS[i].hex));
            cJSON_AddItemToObject(r, "colours", cols);
            cJSON_AddNumberToObject(r, "on", tint_idx);
            cJSON_AddItemToArray(rows, r);
        }

        cJSON_AddItemToArray(pages, make_page("tiles", tr("App Tiles"),
                                              tr("How every app’s tile looks."),
                                              "tiles", rows, NULL));
    }

    /* 4. Control Center (only when settingsKey.available && piccap) */
    {
        const cJSON *sk = h ? cJSON_GetObjectItemCaseSensitive(h, "settingsKey") : NULL;
        if (json_bool(sk, "available", 0) && json_bool(h, "piccap", 0)) {
            cJSON *rows = cJSON_CreateArray();
            int blur = json_bool(p, "ccBlurVideo", 0);
            cJSON_AddItemToArray(rows, make_row_step("blurVideo", tr("Blur Over Video"),
                                                     blur ? tr("On") : tr("Off"),
                                                     tr("Pauses PicCap while the Control Center is open."), NULL));
            cJSON_AddItemToArray(pages, make_page("controlCenter", tr("Control Center"),
                                                  tr("The Control Center over other apps."),
                                                  "controls", rows,
                                                  tr("Over other apps, the Control Center’s glass blurs what’s behind it.\n"
                                                     "The TV captures video for one app at a time, and PicCap has it:\n"
                                                     "Blur Over Video pauses PicCap while the Control Center is open,\n"
                                                     "so its glass can blur the video too.")));
        }
    }

    /* 5. General */
    {
        cJSON *rows = cJSON_CreateArray();
        cJSON *lang_row = build_language_row(st);
        int has_lang = lang_row != NULL;
        if (lang_row) cJSON_AddItemToArray(rows, lang_row);

        int sounds = json_bool(p, "sounds", 1);
        int clock24 = json_bool(p, "clock24", 0);
        cJSON_AddItemToArray(rows, make_row_step("sounds", tr("Sounds"),
                                                 sounds ? tr("On") : tr("Off"),
                                                 tr("A soft tick when focus moves."), NULL));
        cJSON_AddItemToArray(rows, make_row_step("clock", tr("Clock"),
                                                 clock24 ? tr("24-Hour") : tr("12-Hour"),
                                                 tr("The clock at the top right."), NULL));

        const cJSON *layout = cfg ? cJSON_GetObjectItemCaseSensitive(cfg, "layout") : NULL;
        const cJSON *hidden_arr = layout ? cJSON_GetObjectItemCaseSensitive(layout, "hidden") : NULL;
        int hidden = cJSON_IsArray(hidden_arr) ? cJSON_GetArraySize(hidden_arr) : 0;
        if (hidden > 0) {
            char hbuf[32];
            snprintf(hbuf, sizeof hbuf, "%d", hidden);
            cJSON_AddItemToArray(rows, make_row_home("hidden", tr("Hidden Apps"), hbuf,
                                                     tr("Apps you’ve hidden, to show them again."),
                                                     "general", NULL, 0));
        }

        cJSON_AddItemToArray(pages, make_page("general", tr("General"),
                                              has_lang ? tr("Language, sounds, the clock and hidden apps.")
                                                       : tr("Sounds, the clock and hidden apps."),
                                              "settings", rows, NULL));
    }

    /* 6. Accessibility */
    {
        cJSON *rows = cJSON_CreateArray();
        const char *preset = json_str(p, "accessibilityPreset", "");
        const char *active = strcmp(preset, "read") == 0 ? tr("Easy to Read")
                           : strcmp(preset, "navigate") == 0 ? tr("Easy to Navigate")
                           : strcmp(preset, "calm") == 0 ? tr("Calm") : "";
        const char *preset_val = active[0] ? active
                               : (strcmp(preset, "custom") == 0 ? tr("Custom") : tr("Standard"));
        char *about_s = active[0] ? lang_fmt_dup(tr("%s is on."), active)
                                  : strdup(tr("Pick a preset or adjust each setting yourself."));

        cJSON_AddItemToArray(rows, make_row_home("presets", tr("Presets"), preset_val,
                                                 tr("Preview changes before you apply them."),
                                                 "presets", "access", 0));
        cJSON_AddItemToArray(rows, make_row_home("textDisplay", tr("Text & Display"), "",
                                                 tr("Text size, contrast, app labels and transparency."),
                                                 "textDisplay", "text", 0));
        cJSON_AddItemToArray(rows, make_row_home("focusSettings", tr("Focus"), "",
                                                 tr("Highlight the selected app or button."),
                                                 "focusSettings", "focus", 0));
        cJSON_AddItemToArray(rows, make_row_home("motionSettings", tr("Motion"), "",
                                                 tr("Animations, scrolling text and Top Shelf rotation."),
                                                 "motionSettings", "still", 0));
        cJSON_AddItemToArray(rows, make_row_home("remoteControls", tr("Remote Controls"), "",
                                                 tr("Hold time, button repeat and pointer sensitivity."),
                                                 "remoteControls", "hand", 0));
        cJSON_AddItemToArray(rows, make_row_home("audioHints", tr("Audio & Hints"), "",
                                                 tr("Focus sounds, spoken guidance and on-screen tips."),
                                                 "audioHints", "sound", 0));
        cJSON_AddItemToArray(rows, make_row_step("reduceMotion", tr("Reduce Motion"),
                                                 json_bool(p, "reduceMotion", 0) ? tr("On") : tr("Off"),
                                                 "", "still"));
        cJSON_AddItemToArray(rows, make_row_step("reduceTransparency", tr("Reduce Transparency"),
                                                 json_bool(p, "reduceTransparency", 0) ? tr("On") : tr("Off"),
                                                 "", "text"));

        cJSON_AddItemToArray(pages, make_page("accessibility", tr("Accessibility"),
                                              about_s ? about_s : "", "access", rows, NULL));
        free(about_s);
    }

    /* 7. Accounts */
    {
        cJSON *rows = cJSON_CreateArray();
        const cJSON *stremio = a ? cJSON_GetObjectItemCaseSensitive(a, "stremio") : NULL;
        const cJSON *so = a ? cJSON_GetObjectItemCaseSensitive(a, "stremioOrigin") : NULL;
        const cJSON *trakt = a ? cJSON_GetObjectItemCaseSensitive(a, "trakt") : NULL;
        const cJSON *yt = a ? cJSON_GetObjectItemCaseSensitive(a, "youtube") : NULL;

        /* whose they are, where there's more than one person; another is picked in Home+ */
        const cJSON *people = a ? cJSON_GetObjectItemCaseSensitive(a, "people") : NULL, *p = NULL;
        const cJSON *everyone = cJSON_GetObjectItemCaseSensitive(people, "list");
        if (cJSON_GetArraySize(everyone) > 1)
            cJSON_ArrayForEach(p, everyone)
                if (!strcmp(js_str(p, "id"), js_str(people, "now")))
                    cJSON_AddItemToArray(rows, make_row_home("people", tr("Profiles"), js_str(p, "name"),
                                                             tr("Whose accounts these are, and who else is here."), "accounts", NULL, 0));

        if (json_bool(stremio, "connected", 0) || (installed & INST_STREMIO)) {
            cJSON_AddItemToArray(rows, make_row_home("stremio", "Stremio",
                                                     json_bool(stremio, "connected", 0) ? tr("Signed In") : tr("Not Signed In"),
                                                     tr("What you’re partway through, with your Trakt progress."),
                                                     "accounts", NULL, 0));
        }
        if (json_bool(so, "paired", 0) || (installed & INST_STREMIO_ORIGIN)) {
            cJSON_AddItemToArray(rows, make_row_home("stremioOrigin", "Stremio Origin",
                                                     json_bool(so, "paired", 0) ? tr("Paired") : tr("Not Paired"),
                                                     tr("Play From Beginning, on a title in its Top Shelf."),
                                                     "accounts", NULL, 0));
        }
        {
            const char *tv_s = json_bool(trakt, "connected", 0) ? tr("Connected")
                             : json_bool(trakt, "configured", 0) ? tr("Not Connected") : tr("Not Set Up");
            cJSON_AddItemToArray(rows, make_row_home("trakt", "Trakt", tv_s,
                                                     tr("Paused playback, in Stremio’s Top Shelf."),
                                                     "accounts", NULL, 0));
        }
        static const struct { const char *id; const char *label; unsigned int bit; } media_srcs[] = {
            { "jellyfin", "Jellyfin", INST_JELLYFIN },
            { "plex",     "Plex",     INST_PLEX },
            { "emby",     "Emby",     INST_EMBY }
        };
        for (size_t i = 0; i < sizeof media_srcs / sizeof media_srcs[0]; i++) {
            const cJSON *ms = a ? cJSON_GetObjectItemCaseSensitive(a, media_srcs[i].id) : NULL;
            int conn = json_bool(ms, "connected", 0);
            if (conn || (installed & media_srcs[i].bit)) {
                cJSON_AddItemToArray(rows, make_row_home(media_srcs[i].id, media_srcs[i].label,
                                                         conn ? tr("Connected") : tr("Not Connected"),
                                                         tr("What you’re partway through on your server."),
                                                         "accounts", NULL, 0));
            }
        }
        if (json_bool(yt, "connected", 0) || (installed & INST_YOUTUBE)) {
            const char *yv = json_bool(yt, "connected", 0) ? tr("Connected")
                           : json_bool(yt, "configured", 0) ? tr("Not Connected") : tr("Not Set Up");
            cJSON_AddItemToArray(rows, make_row_home("youtube", "YouTube", yv,
                                                     tr("New videos from your subscriptions, in YouTube’s Top Shelf."),
                                                     "accounts", NULL, 0));
        }
        cJSON_AddItemToArray(rows, make_row_home("tmdb", "TMDB",
                                                 tmdb_configured(a) ? tr("Set Up") : tr("Not Set Up"),
                                                 tr("What’s popular on your streaming apps."),
                                                 "accounts", NULL, 0));

        cJSON_AddItemToArray(pages, make_page("accounts", tr("Accounts"),
                                              tr("Continue Watching, and what’s popular on your apps."),
                                              "person", rows,
                                              tr("Each app’s Continue Watching, or what’s popular on it,\n"
                                                 "shows when you focus it in the top row.")));
    }

    /* 8. TV Settings (only when tvApps has entries) */
    if (cJSON_IsArray(tv) && cJSON_GetArraySize(tv) > 0) {
        cJSON *rows = cJSON_CreateArray();
        const cJSON *t = NULL;
        cJSON_ArrayForEach(t, tv) {
            const char *tid = json_str(t, "id", "");
            const char *tlabel = json_str(t, "label", "");
            char *rid = lang_fmt_dup("tv-%s", tid);
            cJSON *r = cJSON_CreateObject();
            cJSON_AddStringToObject(r, "id", rid ? rid : "");
            free(rid);
            cJSON_AddStringToObject(r, "kind", "app");
            cJSON_AddStringToObject(r, "label", tlabel);
            cJSON_AddStringToObject(r, "value", "");
            cJSON_AddStringToObject(r, "desc", "");
            cJSON_AddStringToObject(r, "app", tid);
            cJSON_AddItemToArray(rows, r);
        }
        cJSON_AddItemToArray(pages, make_page("tv", tr("TV Settings"),
                                              tr("LG’s own settings."), "tv", rows, NULL));
    }

    /* 9. About */
    {
        cJSON *rows = cJSON_CreateArray();
        if (st->opts.updates_state && st->opts.updates_act) {
            cJSON *us = st->opts.updates_state(st->opts.ctx);
            int automatic = json_bool(us, "automatic", 0);
            cJSON_Delete(us);
            char vbuf[96];
            snprintf(vbuf, sizeof vbuf, "Home+ %s", st->version);
            cJSON_AddItemToArray(rows, make_row_home("checkUpdates", tr("Check for Updates"), vbuf,
                                                     tr("Check for a newer Home+ release."),
                                                     "updates", NULL, 0));
            cJSON_AddItemToArray(rows, make_row_step("automaticUpdates", tr("Automatic Update Checks"),
                                                     automatic ? tr("On") : tr("Off"),
                                                     tr("Check daily and show a notice when an update is available."),
                                                     NULL));
        }
        cJSON_AddItemToArray(rows, make_row_home("github", tr("Home+ on GitHub"), "",
                                                 tr("The guide, the source and new releases, on your phone."),
                                                 "about", NULL, 0));
        cJSON_AddItemToArray(rows, make_row_home("report", tr("Compatibility Report"), "",
                                                 tr("Say how Home+ runs on this TV, from your phone."),
                                                 "about", NULL, 0));
        cJSON_AddItemToArray(rows, make_row_home("acknowledgements", tr("Acknowledgements"), "",
                                                 tr("Notices for the services Home+ works with."),
                                                 "about", NULL, 0));
        cJSON_AddItemToArray(rows, make_row_home("remove", tr("Remove Home+"), "",
                                                 tr("Undoes everything Home+ set up, then uninstalls it."),
                                                 "about", NULL, 1));

        int elev = st->opts.elevated ? st->opts.elevated(st->opts.ctx) : is_root();
        char *line1 = elev ? lang_fmt_dup(tr("Home+ %s, set up with Homebrew Channel"), st->version)
                           : lang_fmt_dup(tr("Home+ %s, not set up yet"), st->version);
        const char *line2 = tr("MIT licence · github.com/pbalazaar/home-plus");
        StrBuf body;
        sb_init(&body);
        sb_printf(&body, "%s\n%s", line1 ? line1 : "", line2);
        free(line1);

        cJSON_AddItemToArray(pages, make_page("about", tr("About"),
                                              tr("Home+ itself, and removing it."),
                                              "info", rows, body.data ? body.data : ""));
        sb_free(&body);
    }

    cJSON_Delete(a);
    return pages;
}

/* ------------------------------------------------------------------ async snapshot fetch (home + cached apps/tvApps) */

typedef struct {
    Settings *st;
    int is_act;
    SettingsJsonCb json_cb;
    SettingsDoneCb done_cb;
    void *cb_ctx;

    char *row_id;
    int dir;

    int pending;
    int need_apps;
    char req_lang[16];
    char *err; /* the first thing that failed, if any */

    cJSON *home;
    cJSON *apps;
    cJSON *tv;
} FetchJob;

static void fetch_job_free(FetchJob *j)
{
    if (!j) return;
    free(j->err);
    free(j->row_id);
    cJSON_Delete(j->home);
    cJSON_Delete(j->apps);
    cJSON_Delete(j->tv);
    st_unref(j->st);
    free(j);
}

/* The row couldn't be changed: told to whoever asked, and freed here. */
static void act_failed(SettingsDoneCb cb, void *ctx, const char *why)
{
    LangProblem *err = problem_raw(why);
    if (cb) cb(err, ctx);
    problem_free(err);
}

static void on_act_async_done(const LangProblem *err, void *ctx)
{
    FetchJob *j = ctx;
    SettingsDoneCb cb = j->done_cb;
    void *cb_ctx = j->cb_ctx;
    if (!err) log_msg("settings: %s", j->row_id ? j->row_id : "");
    fetch_job_free(j);
    if (cb) cb(err, cb_ctx);
}

static void apply_pref_and_done(FetchJob *j, cJSON *patch)
{
    LangProblem *err = j->st->opts.set_prefs ? j->st->opts.set_prefs(patch, j->st->opts.ctx) : NULL;
    cJSON_Delete(patch);
    if (!err) log_msg("settings: %s", j->row_id);
    SettingsDoneCb cb = j->done_cb;
    void *cb_ctx = j->cb_ctx;
    fetch_job_free(j);
    if (cb) cb(err, cb_ctx);
    problem_free(err);
}

static void run_act_on_snapshot(FetchJob *j)
{
    Settings *st = j->st;
    const char *id = j->row_id ? j->row_id : "";
    int dir = j->dir;
    cJSON *cfg = st->opts.read_config ? st->opts.read_config(st->opts.ctx) : config_read();
    if (!cfg || !cJSON_IsObject(cfg)) { cJSON_Delete(cfg); cfg = cJSON_CreateObject(); }
    const cJSON *p = cJSON_GetObjectItemCaseSensitive(cfg, "prefs");
    const cJSON *h = j->home;

    const char *mode = json_str(h, "mode", "off");
    int chooser = strcmp(mode, "chooser") == 0;
    const cJSON *sk = h ? cJSON_GetObjectItemCaseSensitive(h, "settingsKey") : NULL;
    const cJSON *ik = h ? cJSON_GetObjectItemCaseSensitive(h, "inputKey") : NULL;

    /* Remote & Startup */
    if (strcmp(id, "homeButton") == 0 && chooser) {
        cJSON_Delete(cfg);
        cJSON *body = cJSON_CreateObject();
        cJSON_AddTrueToObject(body, "chooser");
        if (st->opts.set_home) st->opts.set_home(body, st->opts.ctx, on_act_async_done, j);
        else on_act_async_done(NULL, j);
        cJSON_Delete(body);
        return;
    }
    if (strcmp(id, "startupHome") == 0 && !chooser) {
        int cur = json_bool(h, "startupEnabled", 0);
        cJSON_Delete(cfg);
        cJSON *body = cJSON_CreateObject();
        cJSON_AddBoolToObject(body, "startupEnabled", !cur);
        if (st->opts.set_home) st->opts.set_home(body, st->opts.ctx, on_act_async_done, j);
        else on_act_async_done(NULL, j);
        cJSON_Delete(body);
        return;
    }
    if (strcmp(id, "settingsButton") == 0 && json_bool(sk, "available", 0)) {
        int cur = json_bool(sk, "on", 0);
        cJSON_Delete(cfg);
        cJSON *body = cJSON_CreateObject();
        cJSON_AddBoolToObject(body, "settingsKey", !cur);
        if (st->opts.set_home) st->opts.set_home(body, st->opts.ctx, on_act_async_done, j);
        else on_act_async_done(NULL, j);
        cJSON_Delete(body);
        return;
    }
    if (strcmp(id, "inputButton") == 0 && json_bool(ik, "available", 0)) {
        int cur = json_bool(ik, "on", 0);
        cJSON_Delete(cfg);
        cJSON *body = cJSON_CreateObject();
        cJSON_AddBoolToObject(body, "inputKey", !cur);
        if (st->opts.set_home) st->opts.set_home(body, st->opts.ctx, on_act_async_done, j);
        else on_act_async_done(NULL, j);
        cJSON_Delete(body);
        return;
    }

    /* Display & OLED */
    if (strcmp(id, "dimAfter") == 0) {
        int dim = json_int(p, "dimMinutes", 0);
        if (dim == 0) dim = DIM_DEFAULT;
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddNumberToObject(patch, "dimMinutes", along_int(DIM, NDIM, dim, dir));
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "offAfter") == 0) {
        int off = json_int(p, "offMinutes", 0);
        if (off == 0) off = OFF_DEFAULT;
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddNumberToObject(patch, "offMinutes", along_int(OFF, NOFF, off, dir));
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "pixelShift") == 0) {
        int on = json_bool(p, "pixelShift", 1);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "pixelShift", !on);
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "calmColours") == 0) {
        int on = json_bool(p, "calmColours", 1);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "calmColours", !on);
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "topShelf") == 0) {
        int turns = json_bool(p, "shelfTurns", 1);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "shelfTurns", !turns);
        cJSON_AddStringToObject(patch, "accessibilityPreset", "custom");
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "topShelfDetails") == 0) {
        int det = find_details_index(json_str(p, "topShelfDetails", NULL));
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddStringToObject(patch, "topShelfDetails", along_details(DETAILS[det].id, dir));
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "wallpaperEvery") == 0 && has_album(st)) {
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddNumberToObject(patch, "wallpaperMinutes", along_int(NEW_PICTURE, NNEW_PICTURE, immich_minutes(p), dir));
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "appsWithoutArtwork") == 0 && st->opts.wallpaper && st->opts.wallpaper(st->opts.ctx)) {
        cJSON *a = st->opts.accounts ? st->opts.accounts(st->opts.ctx) : NULL;
        int tmdb = tmdb_configured(a);
        cJSON_Delete(a);
        if (tmdb) {
            int trending = strcmp(json_str(p, "appsWithoutArtwork", ""), "trending") == 0;
            cJSON *patch = cJSON_CreateObject();
            cJSON_AddStringToObject(patch, "appsWithoutArtwork", trending ? "wallpaper" : "trending");
            cJSON_Delete(cfg);
            apply_pref_and_done(j, patch);
            return;
        }
    }
    if (strcmp(id, "inputsRow") == 0) {
        int mode = (inputs_mode(p) + (dir < 0 ? 3 : 1)) % 4;
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "inputsRow", mode & INPUTS_ROW);
        cJSON_AddBoolToObject(patch, "inputsGrid", mode & INPUTS_GRID);
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }

    /* App Tiles */
    for (int i = 0; i < NLOOKS; i++) {
        char rid[32];
        snprintf(rid, sizeof rid, "look-%s", LOOKS[i].id);
        if (strcmp(id, rid) == 0) {
            cJSON *patch = cJSON_CreateObject();
            cJSON_AddStringToObject(patch, "iconLook", LOOKS[i].id);
            cJSON_Delete(cfg);
            apply_pref_and_done(j, patch);
            return;
        }
    }
    if (strcmp(id, "tint") == 0) {
        int look_idx = find_look_index(json_str(p, "iconLook", NULL));
        if (strcmp(LOOKS[look_idx].id, "tinted") == 0) {
            int tint = find_tint_index(json_str(p, "iconTint", NULL));
            int to;
            if (dir == SETTINGS_DIR_WRAP) {
                to = (tint + 1) % NTINTS;
            } else {
                to = tint + (dir < 0 ? -1 : 1);
                if (to < 0) to = 0;
                if (to >= NTINTS) to = NTINTS - 1;
            }
            cJSON *patch = cJSON_CreateObject();
            cJSON_AddStringToObject(patch, "iconTint", TINTS[to].name);
            cJSON_Delete(cfg);
            apply_pref_and_done(j, patch);
            return;
        }
    }

    /* Control Center */
    if (strcmp(id, "blurVideo") == 0 && json_bool(sk, "available", 0) && json_bool(h, "piccap", 0)) {
        int cur = json_bool(p, "ccBlurVideo", 0);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "ccBlurVideo", !cur);
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }

    /* General */
    if (strcmp(id, "sounds") == 0) {
        int cur = json_bool(p, "sounds", 1);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "sounds", !cur);
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "clock") == 0) {
        int cur = json_bool(p, "clock24", 0);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "clock24", !cur);
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }

    /* Accessibility quick toggles */
    if (strcmp(id, "reduceMotion") == 0) {
        int cur = json_bool(p, "reduceMotion", 0);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "reduceMotion", !cur);
        cJSON_AddStringToObject(patch, "accessibilityPreset", "custom");
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }
    if (strcmp(id, "reduceTransparency") == 0) {
        int cur = json_bool(p, "reduceTransparency", 0);
        cJSON *patch = cJSON_CreateObject();
        cJSON_AddBoolToObject(patch, "reduceTransparency", !cur);
        cJSON_AddStringToObject(patch, "accessibilityPreset", "custom");
        cJSON_Delete(cfg);
        apply_pref_and_done(j, patch);
        return;
    }

    /* About -> Automatic Update Checks */
    if (strcmp(id, "automaticUpdates") == 0 && st->opts.updates_state && st->opts.updates_act) {
        cJSON *us = st->opts.updates_state(st->opts.ctx);
        int automatic = json_bool(us, "automatic", 0);
        cJSON_Delete(us);
        cJSON_Delete(cfg);
        cJSON *body = cJSON_CreateObject();
        cJSON_AddStringToObject(body, "action", "automatic");
        cJSON_AddBoolToObject(body, "enabled", !automatic);
        st->opts.updates_act(body, st->opts.ctx, on_act_async_done, j);
        cJSON_Delete(body);
        return;
    }

    cJSON_Delete(cfg);
    char *why = lang_fmt_dup("not a setting: %s", id); /* (no one's to translate) */
    SettingsDoneCb cb = j->done_cb;
    void *cb_ctx = j->cb_ctx;
    fetch_job_free(j);
    act_failed(cb, cb_ctx, why ? why : "not a setting");
    free(why);
}

static void fetch_finish(FetchJob *j)
{
    if (--j->pending > 0) return;
    Settings *st = j->st;
    if (!st->alive || j->err) {
        char *why = j->err; /* (the job's to free, but for this) */
        j->err = NULL;
        const char *err = why ? why : "settings closed";
        if (j->is_act) {
            SettingsDoneCb cb = j->done_cb;
            void *cb_ctx = j->cb_ctx;
            fetch_job_free(j);
            act_failed(cb, cb_ctx, err);
        } else {
            SettingsJsonCb cb = j->json_cb;
            void *cb_ctx = j->cb_ctx;
            fetch_job_free(j);
            if (cb) cb(NULL, err, cb_ctx);
        }
        free(why);
        return;
    }

    if (j->need_apps) {
        st->cache_installed = compute_installed(j->apps);
        cJSON_Delete(st->cache_tv);
        st->cache_tv = j->tv ? cJSON_Duplicate(j->tv, 1) : cJSON_CreateArray();
        snprintf(st->cache_lang, sizeof st->cache_lang, "%s", j->req_lang);
        st->cache_at = clock_now_ms();
        st->cache_valid = 1;
    }

    if (j->is_act) {
        run_act_on_snapshot(j);
        return;
    }

    cJSON *cfg = st->opts.read_config ? st->opts.read_config(st->opts.ctx) : config_read();
    if (!cfg || !cJSON_IsObject(cfg)) { cJSON_Delete(cfg); cfg = cJSON_CreateObject(); }

    cJSON *pages = build_pages(st, cfg, j->home, st->cache_installed, st->cache_tv);
    const cJSON *prefs = cJSON_GetObjectItemCaseSensitive(cfg, "prefs");
    cJSON *res = cJSON_CreateObject();
    cJSON_AddTrueToObject(res, "returnValue");
    cJSON_AddItemToObject(res, "pages", pages);
    cJSON_AddItemToObject(res, "prefs", cJSON_IsObject(prefs) ? cJSON_Duplicate(prefs, 1) : cJSON_CreateObject());
    cJSON_Delete(cfg);

    SettingsJsonCb cb = j->json_cb;
    void *cb_ctx = j->cb_ctx;
    fetch_job_free(j);
    if (cb) cb(res, NULL, cb_ctx);
    else cJSON_Delete(res);
}

static void keep_error(FetchJob *j, const char *err)
{
    if (!j->err) j->err = strdup(err);
}

static void on_home_done(cJSON *res, const char *err, void *ctx)
{
    FetchJob *j = ctx;
    if (err) {
        keep_error(j, err);
        cJSON_Delete(res);
    } else {
        j->home = res;
    }
    fetch_finish(j);
}

static void on_apps_done(cJSON *res, const char *err, void *ctx)
{
    FetchJob *j = ctx;
    if (err) {
        keep_error(j, err);
        cJSON_Delete(res);
    } else {
        j->apps = res;
    }
    fetch_finish(j);
}

static void on_tv_done(cJSON *res, const char *err, void *ctx)
{
    FetchJob *j = ctx;
    if (err) {
        keep_error(j, err);
        cJSON_Delete(res);
    } else {
        j->tv = res;
    }
    fetch_finish(j);
}

static void start_fetch(Settings *st, FetchJob *j)
{
    const char *cur_lang = lang_tag();
    int64_t now = clock_now_ms();
    /* (what a press changes doesn't hang on which apps there are) */
    j->need_apps = !j->is_act && (!st->cache_valid || strcmp(st->cache_lang, cur_lang) != 0 || (now - st->cache_at) > APPS_MS);
    snprintf(j->req_lang, sizeof j->req_lang, "%s", cur_lang);

    j->pending = 1; /* guard */
    if (st->opts.home) {
        j->pending++;
        st->opts.home(st->opts.ctx, on_home_done, j);
    } else {
        j->home = cJSON_CreateObject();
    }
    if (j->need_apps) {
        if (st->opts.apps) {
            j->pending++;
            st->opts.apps(st->opts.ctx, on_apps_done, j);
        } else {
            j->apps = cJSON_CreateArray();
        }
        if (st->opts.tv_apps) {
            j->pending++;
            st->opts.tv_apps(st->opts.ctx, on_tv_done, j);
        } else {
            j->tv = cJSON_CreateArray();
        }
    }
    fetch_finish(j);
}

/* ------------------------------------------------------------------ public API */

Settings *settings_new(const SettingsOpts *opts)
{
    Settings *st = calloc(1, sizeof *st);
    if (!st) return NULL;
    st->refcount = 1;
    st->alive = 1;
    if (opts) st->opts = *opts;
    snprintf(st->version, sizeof st->version, "%s",
             (opts && opts->version && opts->version[0]) ? opts->version : HOMEPLUS_VERSION);
    return st;
}

void settings_free(Settings *st)
{
    if (!st) return;
    st->alive = 0;
    st_unref(st);
}

int settings_parse_dir(const cJSON *dir_val)
{
    if (cJSON_IsNumber(dir_val) && dir_val->valuedouble == -1) return SETTINGS_DIR_PREV;
    if (cJSON_IsString(dir_val) && dir_val->valuestring && strcmp(dir_val->valuestring, "next") == 0) {
        return SETTINGS_DIR_WRAP;
    }
    return SETTINGS_DIR_NEXT;
}

void settings_state(Settings *st, SettingsJsonCb cb, void *ctx)
{
    if (!st || !st->alive) {
        if (cb) cb(NULL, "settings closed", ctx);
        return;
    }
    FetchJob *j = calloc(1, sizeof *j);
    if (!j) {
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    st_ref(st);
    j->st = st;
    j->is_act = 0;
    j->json_cb = cb;
    j->cb_ctx = ctx;
    start_fetch(st, j);
}

void settings_act(Settings *st, const char *row_id, int dir, SettingsDoneCb cb, void *ctx)
{
    if (!st || !st->alive) {
        act_failed(cb, ctx, "settings closed");
        return;
    }
    FetchJob *j = calloc(1, sizeof *j);
    if (!j) {
        act_failed(cb, ctx, "out of memory");
        return;
    }
    st_ref(st);
    j->st = st;
    j->is_act = 1;
    j->done_cb = cb;
    j->cb_ctx = ctx;
    j->row_id = strdup(row_id ? row_id : "");
    j->dir = dir;
    start_fetch(st, j);
}

/* Home+ native: what a sheet's buttons and Settings' rows do. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "home.h"

static void home_post(const char *body)
{
    if (S.home_pending) return;
    S.home_pending = 1;
    net_post("/api/home", body, TAG_HOME_SET);
}

static void home_mode(const char *mode, int welcome)
{
    if (S.home_pending) return;
    char body[128];
    int trial = !strcmp(S.home_mode, "off") && strcmp(mode, "off") && S.home_trial_available;
    snprintf(body, sizeof body, "{\"mode\":\"%s\",\"asked\":true%s%s}", mode, trial ? ",\"trial\":\"start\"" : "",
             S.onboarded ? "" : ",\"onboarded\":false");
    S.home_welcome_next = welcome;
    home_post(body);
}

/* Home Chooser sets what the Home button opens: the service asks it to use Home+, and it asks the owner */
static void home_chooser(int welcome)
{
    if (S.home_pending) return;
    S.home_welcome_next = welcome;
    home_post(S.onboarded ? "{\"chooser\":true,\"asked\":true}" : "{\"chooser\":true,\"asked\":true,\"onboarded\":false}");
}

static int chooser(void) { return !strcmp(S.home_mode, "chooser"); }

void run_action(Action act, int arg, const char *id)
{
    App *a = item_app(S.focus);
    App *chosen = act == ACT_DELETE_ASK || act == ACT_DELETE || act == ACT_UNHIDE || act == ACT_RECS ? app_by_id(id) : NULL; /* the button's app, now */
    if (!chosen && (act == ACT_DELETE_ASK || act == ACT_DELETE || act == ACT_UNHIDE)) {
        toast(T("That app is gone"), 3000);
        return;
    }
    switch (act) {
    case ACT_UPDATE_CHECK: updates_open(1); break;
    case ACT_UPDATE_AUTO: updates_action(act, arg); break;
    case ACT_UPDATE_KEEP: updates_keep(); break;
    case ACT_UPDATE_OPEN: updates_channel(id); break;
    case ACT_CC_EDIT: /* the controls wobble; OK moves one, holding OK sizes or removes it */
        S.cc.editing = 1;
        S.cc.picked = -1;
        cc_pack();
        break;
    case ACT_CC_ADD:
        cc_add(arg);
        break;
    case ACT_CC_SIZE:
        cc_resize(arg);
        break;
    case ACT_CC_REMOVE:
        cc_remove();
        break;
    case ACT_CC_RESET:
        cc_post("{\"action\":\"reset\"}");
        break;
    case ACT_PLAY_START: /* (Stremio Origin's link can't say "from the start": only its receiver, paired, can) */
        if (a && is_stremio_origin(a) && !S.origin_paired) origin_offer(id);
        else if (a) resume_title(a, id, 1);
        break;
    case ACT_SO_PAIR: origin_pair(id); break; /* Stremio Origin (origin.c) */
    case ACT_SO_DIGIT: origin_type(); break;
    case ACT_SO_CANCEL: origin_cancel(); break;
    case ACT_SO_FORGET: origin_forget(); break;
    case ACT_RECS: /* the app's own recommendations in its Top Shelf, hidden or back */
        if (chosen) recs_toggle(chosen);
        break;
    case ACT_MOVE: S.moving = layout_ready(); break;
    case ACT_FRONT: if (layout_ready()) move_item_to(0), save_layout(); break;
    case ACT_SORT: /* asks first: the order it replaces can't be had back */
        if (arg) { sort_apps(); break; }
        if (!layout_ready()) break;
        sheet_open(T("Sort Apps by Name?"));
        sheet_body(T("This replaces the order your apps are in now. You can still move them afterwards."));
        sheet_add(T("Sort by Name"), ACT_SORT, 1, 0);
        sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
        S.sheet.index = 1; /* Cancel first, so a stray OK keeps your order */
        break;
    case ACT_DELETE_ASK: { /* tvOS's question */
        char t[ID_LEN + 32];
        text_fmt(t, sizeof t, T("Delete \xE2\x80\x9C%s\xE2\x80\x9D?"), chosen->title);
        sheet_open(t);
        sheet_body(T("Deleting this app also deletes its data."));
        sheet_add_app(T("Delete"), ACT_DELETE, chosen->id, 1);
        sheet_add(T("Cancel"), ACT_CANCEL, 0, 0);
        S.sheet.index = 1; /* Cancel first, so a stray OK keeps the app */
        break;
    }
    case ACT_DELETE: {
        App *d = chosen;
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", d->id);
        char *body = cJSON_PrintUnformatted(o);
        net_post("/api/remove", body, TAG_DELETED);
        free(body);
        cJSON_Delete(o);
        d->deleted = 1; /* its tile goes now; the app list catches up once the TV has deleted it */
        rebuild_items();
        char msg[ID_LEN + 32];
        text_fmt(msg, sizeof msg, T("Deleting %s\xE2\x80\xA6"), d->title);
        toast(msg, 3000);
        break;
    }
    case ACT_HIDE:
        if (a && S.nhidden < MAX_APPS && layout_ready()) {
            char msg[200];
            text_fmt(msg, sizeof msg, T("%s is now in Hidden, at the end"), a->title);
            copy_id(S.hidden[S.nhidden++], a->id);
            save_layout();
            inputs_rebuild();
            rebuild_items();
            toast(msg, 3000);
        }
        break;
    case ACT_UNHIDE:
    case ACT_UNHIDE_ALL:
        if (!layout_ready()) break;
        for (int i = 0; i < S.nhidden; i++) {
            if (act == ACT_UNHIDE_ALL || !strcmp(S.hidden[i], chosen->id)) {
                memmove(&S.hidden[i], &S.hidden[i + 1], (S.nhidden - i - 1) * ID_LEN);
                S.nhidden--;
                i--;
            }
        }
        inputs_rebuild();
        rebuild_items();
        save_layout();
        break;
    case ACT_HOME_MODE:
        if (!S.default_home_enabled)
            home_mode(!strcmp(S.home_mode, "watch") ? "redirect" : "watch", 0);
        break;
    case ACT_REMOTE_RESET:
        if (chooser()) { settings_page(PAGE_HOME, 0); break; }
        if (!arg) {
            sheet_open(T("Restore LG Defaults?"));
            sheet_body(T("Restore LG Home and turn off Home+ at startup and the Settings and Input shortcuts."));
            sheet_add(T("Restore LG Defaults"), ACT_REMOTE_RESET, 1, 1);
            sheet_add(T("Cancel"), ACT_UP, 0, 0);
            S.sheet.page = PAGE_CONFIRM;
            S.sheet.index = 1;
            S.sheet.parent = PAGE_ADVANCED;
            S.sheet.parent_index = S.at_index;
        } else {
            /* (both keys whatever they are: one whose LG Input Hook isn't running isn't on, and its bind is there) */
            home_post("{\"mode\":\"off\",\"startupEnabled\":false,\"settingsKey\":false,\"inputKey\":false}");
            settings_page(PAGE_HOME, 0);
        }
        break;
    case ACT_DEFAULT_HOME:
        if (!S.default_home_enabled && !S.default_home_available) {
            toast(S.default_home_reason[0] ? S.default_home_reason : T("Default Home+ isn\xE2\x80\x99t available on this TV"), 6000);
            break;
        }
        home_post(S.default_home_enabled ? "{\"defaultHome\":false}" : "{\"defaultHome\":true}");
        break;
    case ACT_STARTUP:
        home_post(S.startup_enabled ? "{\"startupEnabled\":false}" : "{\"startupEnabled\":true}");
        break;
    case ACT_SETUP_RETRY:
        setup_retry_now();
        break;
    case ACT_DESIGN:
        if (S.at_page == PAGE_WELCOME) S.welcome_access = 1;
        settings_page(arg, 0);
        break;
    case ACT_ACCESS_STEP: case ACT_PRESET: access_change(act, arg, 1); break;
    case ACT_GUIDE: design_try(arg); break;
    case ACT_TRIAL: {
        char body[160];
        snprintf(body, sizeof body, "{\"trial\":\"%s\",\"trialId\":\"%s\"}",
                 arg == 0 ? "keep" : arg == 1 ? "restore" : "extend", S.trial_id);
        home_post(body);
        break;
    }
    case ACT_HOME_YES:
        if (chooser()) home_chooser(S.at_page == PAGE_WELCOME);
        else home_mode(S.noflash_available ? "redirect" : "watch", S.at_page == PAGE_WELCOME);
        break;
    case ACT_HOME_CHOOSER:
        home_chooser(0);
        break;
    case ACT_HOME_NO:
        home_mode("off", S.at_page == PAGE_WELCOME);
        break;
    case ACT_WELCOME_NEXT:
        welcome_next();
        break;
    case ACT_WELCOME_SKIP:
        welcome_finish();
        break;
    case ACT_SETTINGS_KEY:
        home_post(S.settings_key ? "{\"settingsKey\":false}" : "{\"settingsKey\":true}");
        break;
    case ACT_INPUT_KEY:
        home_post(S.input_key ? "{\"inputKey\":false}" : "{\"inputKey\":true}");
        break;
    case ACT_HOME_TOGGLE: {
        int on = S.home_mode[0] && strcmp(S.home_mode, "off");
        home_mode(on ? "off" : S.noflash_available ? "redirect" : "watch", 0);
        break;
    }
    case ACT_REMOVE_ASK:
        sheet_open(T("Remove Home+?"));
        sheet_body(T("This deletes Home+\xE2\x80\x99s boot script, settings and sign-ins,\nturns off the Home button takeover and uninstalls Home+."));
        sheet_add(T("Remove Home+"), ACT_REMOVE, 0, 1);
        sheet_add(T("Cancel"), ACT_UP, 0, 0);
        S.sheet.index = 1; /* Cancel first, so a stray OK keeps Home+ */
        if (S.at_page) S.sheet.page = PAGE_CONFIRM, S.sheet.parent = S.at_page, S.sheet.parent_index = S.at_index;
        break;
    case ACT_REMOVE:
        setup_set(SETUP_REMOVING);
        net_post("/api/uninstall", "{}", TAG_UNINSTALL);
        break;
    case ACT_ABOUT_CODE: /* About, for a phone: a QR code for Home+'s page on GitHub (0) or the form for a compatibility report
                          * (1). The service draws those two and no other (service/src/about.c). Done and Back go back
                          * to the row */
        sheet_open(arg ? T("Compatibility Report") : T("Home+ on GitHub"));
        sheet_body(arg ? T("Scan this with your phone to say how Home+ runs on this TV.\n"
                           "The form is on GitHub, with your Home+ version filled in.\n"
                           "It needs a GitHub account.")
                       : T("Scan this with your phone, or go to\ngithub.com/pbalazaar/home-plus"));
        S.qr_gen++;
        S.sheet_qr_s = arg ? 420 : 360; /* the form's address is the longer one: more modules, as big on a bigger card */
        net_get_image(arg ? "/api/about/qr/report" : "/api/about/qr/project", TAG_QR, 0, S.qr_gen, 0, 0, 0, PRIO_NOW);
        sheet_add(T("Done"), ACT_UP, 0, 0);
        if (S.at_page) S.sheet.page = PAGE_CONFIRM, S.sheet.parent = S.at_page, S.sheet.parent_index = S.at_index;
        break;
    case ACT_ABOUT_NOTICES: /* the notices About's own lines have no room for */
        sheet_open(T("Acknowledgements"));
        sheet_body(T("Not affiliated with LG, Apple, Google, Stremio, Trakt,\nJellyfin, Plex or Emby.\n"
                     "Uses the TMDB API but is not endorsed or certified by TMDB.\n"
                     "Streaming availability data from JustWatch.\n"
                     "Uses YouTube API Services: youtube.com/t/terms"));
        sheet_add(T("Done"), ACT_UP, 0, 0);
        if (S.at_page) S.sheet.page = PAGE_CONFIRM, S.sheet.parent = S.at_page, S.sheet.parent_index = S.at_index;
        break;
    case ACT_MEDIA_LINK: { /* the service gets a code (Jellyfin: after finding the server); Emby has none, so a phone signs in */
        if (arg == SRC_EMBY) {
            run_action(ACT_KEYS, arg, id);
            break;
        }
        char path[48];
        snprintf(path, sizeof path, "/api/%s/link", SRC_ID[arg]);
        char wait[200];
        if (arg == SRC_JELLYFIN) text_fmt(wait, sizeof wait, T("Looking for your Jellyfin server\xE2\x80\xA6"));
        else text_fmt(wait, sizeof wait, T("Asking %s for a code\xE2\x80\xA6"), SRC_NAME[arg]);
        toast(wait, 6000);
        signin_start(path, TAG_MEDIA_LINK, arg);
        if (S.at_page != PAGE_CONFIRM) settings_again();
        break;
    }
    case ACT_MEDIA_UNLINK: {
        char path[48];
        snprintf(path, sizeof path, "/api/%s/disconnect", SRC_ID[arg]);
        net_post(path, "{}", 0);
        S.src_connected[arg] = 0;
        if (arg == SRC_STREMIO) S.rail_stremio = 0;
        if (S.rail_source == arg) S.rail_source = SRC_NONE, rail_clear();
        if (S.at_page == PAGE_CONFIRM) settings_page(PAGE_ACCOUNTS, S.at_parent_index);
        else settings_again();
        break;
    }
    case ACT_TRAKT_LINK:
        toast(T("Asking Trakt for a code\xE2\x80\xA6"), 4000);
        signin_start("/api/trakt/link", TAG_TRAKT_LINK, 0);
        break;
    case ACT_TRAKT_UNLINK:
        net_post("/api/trakt/disconnect", "{}", 0);
        S.trakt_connected = 0;
        S.rail_sig[0] = 0;
        rail_request(SRC_STREMIO);
        toast(T("Trakt disconnected"), 3000);
        if (S.at_page == PAGE_CONFIRM) settings_page(PAGE_ACCOUNTS, S.at_parent_index);
        else settings_again();
        break;
    case ACT_YOUTUBE_LINK:
        toast(T("Asking Google for a code\xE2\x80\xA6"), 6000);
        signin_start("/api/youtube/link", TAG_YOUTUBE_LINK, 0);
        break;
    case ACT_YOUTUBE_UNLINK: /* (the service says YouTube's Top Shelf changed: the "featured" event) */
        net_post("/api/youtube/disconnect", "{}", 0);
        S.youtube_connected = 0;
        toast(T("YouTube disconnected"), 3000);
        if (S.at_page == PAGE_CONFIRM) settings_page(PAGE_ACCOUNTS, S.at_parent_index);
        else settings_again();
        break;
    case ACT_ACCOUNT_ASK: { /* signing out (unpairing) asks first; Cancel and Back go back to Accounts */
        char title[120];
        int origin = arg == ACCOUNT_STREMIO_ORIGIN;
        if (origin) text_fmt(title, sizeof title, T("Unpair Stremio Origin?"));
        else text_fmt(title, sizeof title, T("Sign Out of %s?"), arg == ACCOUNT_YOUTUBE ? "YouTube" : arg == SRC_COUNT ? "Trakt" : SRC_NAME[arg]);
        sheet_open(title);
        sheet_body(origin ? T("Its titles still play from where you left off.\nPlay From Beginning asks to pair again.")
                   : arg == ACCOUNT_YOUTUBE ? T("Your subscriptions leave YouTube\xE2\x80\x99s Top Shelf until you sign in again.")
                                            : T("Its Continue Watching leaves the Top Shelf until you sign in again."));
        if (origin) sheet_add(T("Unpair"), ACT_SO_FORGET, arg, 1);
        else sheet_add(T("Sign Out"), arg == ACCOUNT_YOUTUBE ? ACT_YOUTUBE_UNLINK : arg == SRC_COUNT ? ACT_TRAKT_UNLINK : ACT_MEDIA_UNLINK, arg, 1);
        sheet_add(T("Cancel"), ACT_UP, 0, 0);
        S.sheet.index = 1; /* Cancel first, so a stray OK keeps the sign-in */
        S.sheet.page = PAGE_CONFIRM;
        S.sheet.parent = PAGE_ACCOUNTS;
        S.sheet.parent_index = S.at_index;
        break;
    }
    case ACT_UP:
        if (S.at_page == PAGE_KEYS) keys_close();
        if (S.sheet.parent) settings_page(S.sheet.parent, S.sheet.parent_index);
        else sheet_dismiss();
        break;
    case ACT_KEYS: /* TMDB's, Trakt's, YouTube's keys, Jellyfin's server address and Emby's sign-in, entered on a phone: the service opens a page for it, its link a QR code. A wallpaper's picture, or its album's link, is sent from there too */
        S.keys_for = arg;
        net_post("/api/keys/open", arg == SRC_EMBY ? "{\"for\":\"emby\"}" : arg == KEYS_WALLPAPER ? "{\"for\":\"wallpaper\"}" : "{}", TAG_KEYS);
        if (S.at_page != PAGE_CONFIRM) settings_again();
        break;
    case ACT_PEOPLE:
    case ACT_PERSON:
    case ACT_PERSON_USE:
    case ACT_PERSON_CHOICE:
    case ACT_PERSON_NAME:
    case ACT_PERSON_COLOR:
    case ACT_PERSON_NO_PICTURE:
    case ACT_PERSON_REMOVE: people_action(act, arg, id); break; /* (people.c) */
    case ACT_WALLPAPER: wall_action(arg); break; /* Settings' Wallpaper row and its sheet (wallpaper.c) */
    case ACT_WALL_EVERY: { /* how often another photo comes from the wallpaper's album (the service keeps to it) */
        static const int every[] = { 15, 60, 1440 };
        char body[48];
        int k = S.wall_minutes == 15 ? 0 : S.wall_minutes == 60 ? 1 : 2;
        S.wall_minutes = every[(k + (arg < 0 ? 2 : 1)) % 3];
        snprintf(body, sizeof body, "{\"wallpaperMinutes\":%d}", S.wall_minutes);
        net_post("/api/prefs", body, 0);
        settings_again();
        break;
    }
    case ACT_ARTLESS: /* with a wallpaper and a TMDB key: which of the two an app with no artwork shows. The service says
                       * their Top Shelf changed (the "featured" event), and they ask again */
        S.artless_trending = !S.artless_trending;
        net_post("/api/prefs", S.artless_trending ? "{\"appsWithoutArtwork\":\"trending\"}" : "{\"appsWithoutArtwork\":\"wallpaper\"}", 0);
        settings_again();
        break;
    case ACT_ACCESSIBILITY:
        settings_page(PAGE_ACCESS, 0);
        break;
    case ACT_PAGE: /* a Settings page (App Tiles on the look that's on) */
        settings_page(arg, arg == PAGE_ICONS ? S.icon_look : 0);
        break;
    case ACT_HIDDEN: /* Back returns to its row */
        open_hidden_sheet();
        S.sheet.parent = S.at_page;
        S.sheet.parent_index = S.at_index;
        break;
    case ACT_LANGUAGES: /* the list of languages (language.c): Back returns to its row */
        language_list();
        if (S.at_page == PAGE_WELCOME) S.sheet.it[S.sheet.n - 1].act = ACT_UP;
        S.sheet.parent = S.at_page;
        S.sheet.parent_index = S.at_index;
        break;
    case ACT_LANGUAGE: /* one picked there: back on the Language row, which says so */
        language_pick(id);
        settings_page(S.sheet.parent == PAGE_WELCOME ? PAGE_WELCOME : PAGE_GENERAL, S.at_parent_index);
        break;
    case ACT_LANGUAGE_OFFER: /* Use %s (1) or Keep English (0) on the one-time draft offer */
        language_offer_answer(arg);
        break;
    case ACT_LANGUAGE_REPORT: /* QR code for the translation correction form on GitHub (service/src/about.c) */
        sheet_open(T("Report a Wrong Line"));
        sheet_body(T("Scan this with your phone to report a wrong line in this translation.\n"
                     "The form is on GitHub, with the language and your Home+ version filled in.\n"
                     "It needs a GitHub account."));
        S.qr_gen++;
        S.sheet_qr_s = 420;
        net_get_image("/api/about/qr/translation", TAG_QR, 0, S.qr_gen, 0, 0, 0, PRIO_NOW);
        sheet_add(T("Done"), ACT_UP, 0, 0);
        S.sheet.page = PAGE_CONFIRM;
        S.sheet.parent = PAGE_LANGUAGES;
        S.sheet.parent_index = S.at_parent_index;
        break;
    case ACT_CLOCK:
        S.clock24 = !S.clock24;
        S.clock_min = -1; /* redraw the clock now */
        net_post("/api/prefs", S.clock24 ? "{\"clock24\":true}" : "{\"clock24\":false}", 0);
        settings_again();
        break;
    case ACT_DIM:
    case ACT_OFF: { /* each press steps to the next choice (arg -1: Left, to the one before) */
        static const int dim[] = { 1, 2, 5, 10, -1 }, off[] = { 5, 10, 20, 30, 60, -1 };
        int is_dim = act == ACT_DIM, n = is_dim ? 5 : 6;
        const int *opt = is_dim ? dim : off;
        Uint32 cur = is_dim ? S.idle_dim_ms : S.idle_off_ms, dflt = is_dim ? IDLE_DIM_MS : IDLE_OFF_MS;
        int now = cur == IDLE_NEVER ? -1 : (int)((cur ? cur : dflt) / 60000), k = 0;
        while (k < n && opt[k] != now) k++;
        int next = opt[(k + (arg < 0 ? n - 1 : 1)) % n];
        Uint32 ms = next < 0 ? IDLE_NEVER : (Uint32)next * 60000;
        if (is_dim) S.idle_dim_ms = ms;
        else S.idle_off_ms = ms;
        char body[48];
        snprintf(body, sizeof body, "{\"%s\":%d}", is_dim ? "dimMinutes" : "offMinutes", next);
        net_post("/api/prefs", body, 0);
        settings_again();
        break;
    }
    case ACT_FINISH_LOOK:
    case ACT_ICON_LOOK: { /* the tiles behind the sheet change as it's picked */
        static const char *const pref[] = { "default", "dark", "clear", "tinted" };
        char body[40];
        int family = act == ACT_FINISH_LOOK && arg;
        if (act == ACT_FINISH_LOOK) arg = S.preview_look;
        if (S.at_page == PAGE_WELCOME && act == ACT_ICON_LOOK) {
            S.preview_look = arg;
            S.sheet.index = 4;
            break;
        }
        S.icon_look = arg;
        snprintf(body, sizeof body, "{\"iconLook\":\"%s\"}", pref[arg]);
        net_post("/api/prefs", body, 0);
        if (act == ACT_FINISH_LOOK) welcome_finish();
        else settings_again();
        if (family) people_first();
        break;
    }
    case ACT_ICON_TINT: { /* OK steps to the next colour; a click picks the one under the pointer */
        int i = S.ptr_press && S.click_x >= 0 ? swatch_at((float)S.click_x) : -1;
        icon_tint_set(i >= 0 ? i : (S.icon_tint + 1) % NTINTS);
        break;
    }
    case ACT_SHELF: /* the carousel turns to its next title every 10 s, or waits for Up and Left/Right */
        S.shelf_still = !S.shelf_still;
        S.preset = 4;
        net_post("/api/prefs", S.shelf_still ? "{\"shelfTurns\":false,\"accessibilityPreset\":\"custom\"}" : "{\"shelfTurns\":true,\"accessibilityPreset\":\"custom\"}", 0);
        settings_again();
        break;
    case ACT_SHELF_DETAILS: {
        static const char *const pref[] = { "off", "compact", "full" };
        int next = (S.shelf_details + (arg < 0 ? 2 : 1)) % 3;
        char body[48];
        shelf_set_details(next);
        snprintf(body, sizeof body, "{\"topShelfDetails\":\"%s\"}", pref[next]);
        net_post_for("/api/prefs", body, TAG_PREFS, 0, S.people.mine);
        settings_again();
        break;
    }
    case ACT_ORBIT:
        S.orbit_off = !S.orbit_off;
        if (S.orbit_off) r_set_offset(0, 0);
        net_post("/api/prefs", S.orbit_off ? "{\"pixelShift\":false}" : "{\"pixelShift\":true}", 0);
        settings_again();
        break;
    case ACT_INPUTS_ROW: {
        int mode = (!S.inputs_off + 2 * S.inputs_grid + (arg < 0 ? 3 : 1)) % 4;
        char body[64];
        S.inputs_off = !(mode & 1);
        S.inputs_grid = mode >= 2;
        snprintf(body, sizeof body, "{\"inputsRow\":%s,\"inputsGrid\":%s}",
                 S.inputs_off ? "false" : "true", S.inputs_grid ? "true" : "false");
        net_post("/api/prefs", body, 0);
        inputs_rebuild();
        rebuild_items_keep();
        settings_again();
        break;
    }
    case ACT_CALM: /* covers are made from the icons: fetch them again to remake them */
        S.vivid_covers = !S.vivid_covers;
        net_post("/api/prefs", S.vivid_covers ? "{\"calmColours\":false}" : "{\"calmColours\":true}", 0);
        request_icons();
        settings_again();
        break;
    case ACT_REDUCE_MOTION:
    case ACT_REDUCE_TRANSPARENCY: {
        int *flag = act == ACT_REDUCE_MOTION ? &S.reduce_motion : &S.reduce_transparency;
        *flag = !*flag;
        char body[64];
        snprintf(body, sizeof body, "{\"%s\":%s}", act == ACT_REDUCE_MOTION ? "reduceMotion" : "reduceTransparency",
                 *flag ? "true" : "false");
        net_post("/api/prefs", body, 0);
        settings_again();
        break;
    }
    case ACT_CC_BLUR_VIDEO:
        S.cc_blur_video = !S.cc_blur_video;
        net_post("/api/prefs", S.cc_blur_video ? "{\"ccBlurVideo\":true}" : "{\"ccBlurVideo\":false}", 0);
        settings_again();
        break;
    case ACT_SOUNDS:
        S.sounds_off = !S.sounds_off;
        snd_enable(!S.sounds_off);
        net_post("/api/prefs", S.sounds_off ? "{\"sounds\":false}" : "{\"sounds\":true}", 0);
        settings_again();
        break;
    default: break;
    }
}

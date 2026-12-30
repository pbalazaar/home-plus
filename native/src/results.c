/* Home+ native: the service's answers, as they arrive. */
#include <stdio.h>
#include <string.h>
#include <strings.h>

#include "home.h"

/* ------------------------------------------------------------------ results */

/* A sign-in's QR code goes on a white card, like a printed one. Plex's is white on transparency
 * (for a dark page), so on the card its modules vanished: a code with see-through parts is ink,
 * drawn black. An opaque one is printed already, dark on light. */
static void qr_ink(unsigned char *px, int w, int h)
{
    size_t n = (size_t)w * h, clear = 0;
    for (size_t i = 0; i < n; i++) clear += px[i * 4 + 3] < 128;
    if (clear < n / 4) return;
    for (size_t i = 0; i < n; i++) px[i * 4] = px[i * 4 + 1] = px[i * 4 + 2] = 0;
}

/* The picture's texture, the caller's from now on: made already, a part at a time (main.c), or else here */
Tex *result_tex(Result *r)
{
    Tex *t = r->tex;
    r->tex = NULL;
    return t ? t : r->rgba ? r_tex(r->rgba, r->w, r->h) : NULL;
}

int handle_result(Result *r)
{
    switch (r->tag) {
    default:  /* (a post that wants no answer: the log) */
        return 0;
    case TAG_WAKE:
        if (r->status == 200) on_awake();
        return 0;
    case TAG_UPDATES:
    case TAG_UPDATE_ACTION:
        updates_result(r);
        break;
    case TAG_LAYOUT:
        if (r->generation != S.people.mine) break; /* (someone else's: theirs is asked for by itself) */
        if (r->status == 200) parse_layout(r->body);
        if (!S.layout_loaded && !S.next_retry) { /* asked for again by itself, 2 s later, then after twice as long each time (64 s at most) */
            S.next_retry = (SDL_GetTicks() + (2000u << S.layout_tries)) | 1;
            if (S.layout_tries < 5) S.layout_tries++;
        }
        break;
    case TAG_STATUS: {
        int step = S.setup;
        on_status(r);
        if (S.setup == step && S.setup_retry) return 0; /* (still looking for it: nothing to draw) */
        break;
    }
    case TAG_LANGUAGE:
        on_language(r);
        break;
    case TAG_ELEVATE:
        on_elevate(r);
        break;
    case TAG_RESTART:
        return 0; /* the service exits; setup_retry wakes it and checks again */
    case TAG_UNINSTALL:
        if (r->status == 200) {
            sheet_open(T("Home+ Is Being Removed"));
            sheet_body(T("Press Home to go back to LG\xE2\x80\x99s home screen."));
            S.sheet.locked = 1;
        } else {
            S.setup = SETUP_DONE;
            sheet_close();
            toast(T("Couldn\xE2\x80\x99t remove Home+"), 4000);
        }
        break;
    case TAG_APPS:
        if (r->status == 200 && parse_apps(r->body, r->generation)) {
            S.service_ok = 1;
            S.none_since = 0; /* (the next time it fails, it has as long again) */
        } else {
            S.service_ok = 0;
            /* service not up yet (or no apps in its answer): start it, then retry */
            int first = !S.none_since, wait = waited(&S.none_since) < 20000;
            if (wait) {
                net_wake_service(TAG_WAKE);
                S.next_retry = (SDL_GetTicks() + APPS_AGAIN_MS) | 1;
            }
            if (!wait && !S.napps && S.setup == SETUP_DONE) { /* tried: not placeholders for good, but why and Try Again */
                S.toast_until = SDL_GetTicks();
                setup_set(SETUP_FAILED);
            } else if (!first) { /* (not for a moment: it may have started again) */
                toast(wait ? T("Starting the Home+ service\xE2\x80\xA6") : T("The Home+ service isn\xE2\x80\x99t responding. Restart the TV, or reinstall Home+."), 600000);
            }
        }
        if (S.service_ok && (Sint32)(S.toast_until - SDL_GetTicks()) > 100000) S.toast_until = SDL_GetTicks();
        break;
    case TAG_STREMIO:
        if (r->generation != S.people.turn) break; /* (of whoever was in use before) */
        if (r->status == 200) parse_continue(r->body, r->index > SRC_NONE && r->index < SRC_COUNT ? r->index : SRC_STREMIO);
        else if (r->index == S.rail_req) S.rail_req = SRC_NONE;
        break;
    case TAG_CONTROL: {
        int ran = r->generation == S.cc.ran_by ? S.cc.ran : -1; /* the control this is the answer of */
        if (r->generation == S.cc.ran_by) S.cc.ran = -1;
        int own = r->status == 200 && parse_control(r->body, r->generation); /* the TV's own state is on show */
        if (r->status != 200 && ran >= 0 && ran < S.cc.n) { /* a control the TV refused shakes, and says so */
            S.cc.it[ran].shake = SDL_GetTicks();
            cc_problem(T("The TV didn\xE2\x80\x99t do that"));
        } else if (r->status && r->status != 200 && r->index != CC_QUIET) {
            toast(T("The TV didn\xE2\x80\x99t do that"), 3000);
        }
        if (r->index == CC_DO) cc_answered(r->generation, own);
        break;
    }
    case TAG_FEATURED:
        S.feat_req = -1;
        if (r->generation != S.generation || r->index < 0 || r->index >= S.napps) return 0;
        if (S.feat_turn != S.people.turn && !strcmp(S.apps[r->index].id, YOUTUBE_APP)) break; /* someone else's subscriptions */
        if (r->status == 200) parse_featured(r->body, &S.apps[r->index]);
        else S.apps[r->index].feat = 3; /* not this time */
        break;
    case TAG_SYSTEM:
        if (r->status == 200) parse_system(r->body);
        break;
    case TAG_RUNNING:
        if (r->status == 200) sw_fill(r->body);
        else if (S.recents.loading) S.recents.loading = 0, S.recents.failed = 1;
        break;
    case TAG_PEOPLE:
        on_people(r);
        break;
    case TAG_FACE:
        return on_face(r);
    case TAG_DELETED: /* its tile went when you chose Delete: if the TV said no, it comes back */
        if (r->status != 200) {
            cJSON *o = r->body ? cJSON_Parse(r->body) : NULL;
            char msg[300];
            const char *why = o ? jstr(o, "errorText") : "";
            if (why[0]) text_fmt(msg, sizeof msg, T("Couldn\xE2\x80\x99t delete it: %s"), why);
            else text_fmt(msg, sizeof msg, "%s", T("Couldn\xE2\x80\x99t delete it: the TV didn\xE2\x80\x99t answer"));
            cJSON_Delete(o);
            for (int i = 0; i < S.napps; i++) S.apps[i].deleted = 0;
            rebuild_items();
            toast(msg, 4000);
        } else {
            apps_ask(); /* the list without it, once webOS has caught up */
        }
        break;
    case TAG_CLOSED:
        if (r->status != 200) toast(T("Couldn\xE2\x80\x99t close that app"), 2500);
        break;
    case TAG_EVENTS:
        /* SAM is bringing Home+ back (the Home button): LG's SDL finishes that as it pumps, every 100 ms while
         * hidden, so it pumps every 10 for a moment */
        if (r->body && strstr(r->body, "\"wake\"") && S.offscreen) S.keys_until = SDL_GetTicks() + 300;
        if (r->body && strstr(r->body, "\"controlCenter\"")) settings_key();
        if (r->body && strstr(r->body, "\"inputs\"")) input_key();
        if (r->body && strstr(r->body, "\"keys\"")) net_get_json("/api/keys", TAG_KEYS_STATUS, 0, S.people.turn); /* pasted on a phone */
        if (r->body && strstr(r->body, "\"people\"")) people_changed(); /* someone was added on a phone, or another is in use */
        if (r->body && strstr(r->body, "\"language\"")) language_ask(); /* the TV's changed, or one was picked over another app */
        if (r->body && strstr(r->body, "\"prefs\"")) prefs_ask(); /* TV Audio Guidance changed */
        if (r->body && strstr(r->body, "\"featured\"")) /* an app's Top Shelf changed (YouTube's subscriptions): asked again when on show */
            for (int i = 0; i < S.napps; i++) if (S.apps[i].feat) S.apps[i].feat_refresh = 1;
        if (r->body && strstr(r->body, "\"continue\"")) { /* what it gave at once was from before: there's another list */
            rail_request(SRC_STREMIO);
            if (want_source() > SRC_STREMIO) rail_request(want_source());
        }
        if (r->body && strstr(r->body, "\"apps\"")) apps_ask(); /* an input plugged in or out: the inputs' row follows */
        if (r->body && strstr(r->body, "\"wallpaper\"")) wall_ask(); /* a picture sent from a phone, an album's next one, or none any more */
        if (r->body && strstr(r->body, "\"release\"")) updates_changed();
        if (r->body && strstr(r->body, "\"rest\"")) S.rest_asked = 1;
        if (r->body) { /* asked for from the Control Center over another app, which brings Home+ to the front */
            int want = strstr(r->body, "\"settings\"") ? OPEN_SETTINGS : strstr(r->body, "\"recents\"") ? OPEN_RECENTS
                     : strstr(r->body, "\"accessibility\"") ? OPEN_ACCESSIBILITY : strstr(r->body, "\"general\"") ? OPEN_GENERAL
                     : strstr(r->body, "\"accounts\"") ? OPEN_ACCOUNTS : strstr(r->body, "\"about\"") ? OPEN_ABOUT
                     : strstr(r->body, "\"updates\"") ? OPEN_UPDATES : strstr(r->body, "\"display\"") ? OPEN_DISPLAY : 0;
            static const char *const pages[] = { "homeButton", "remoteGuide", "remoteAdvanced", "presets",
                "textDisplay", "focusSettings", "motionSettings", "remoteControls", "audioHints", NULL };
            for (int i = 0; !want && pages[i]; i++) {
                char event[48];
                snprintf(event, sizeof event, "\"%s\"", pages[i]);
                if (strstr(r->body, event)) {
                    snprintf(S.design_request, sizeof S.design_request, "%s", pages[i]);
                    want = OPEN_DESIGN;
                }
            }
            if (want) open_asked(want); /* (while hidden too: coming back leaves it open) */
        }
        break;
    case TAG_HOME:
    case TAG_HOME_SET:
    case TAG_KEY_SET: {
        cJSON *o = r->status == 200 && r->body ? cJSON_Parse(r->body) : NULL;
        int valid = o && jstr(o, "mode")[0];
        if (valid) {
            snprintf(S.home_mode, sizeof S.home_mode, "%s", jstr(o, "mode"));
            S.noflash_active = cJSON_IsTrue(cJSON_GetObjectItem(o, "noFlashActive"));
            S.noflash_available = cJSON_IsTrue(cJSON_GetObjectItem(o, "noFlashAvailable"));
            S.default_home_enabled = cJSON_IsTrue(cJSON_GetObjectItem(o, "defaultHomeEnabled"));
            S.default_home_available = cJSON_IsTrue(cJSON_GetObjectItem(o, "defaultHomeAvailable"));
            text_fmt(S.default_home_reason, sizeof S.default_home_reason, "%s", jstr(o, "defaultHomeReason"));
            S.startup_enabled = cJSON_IsTrue(cJSON_GetObjectItem(o, "startupEnabled"));
            cJSON *sk = cJSON_GetObjectItem(o, "settingsKey");
            S.settings_key = cJSON_IsTrue(cJSON_GetObjectItem(sk, "on"));
            S.settings_key_available = cJSON_IsTrue(cJSON_GetObjectItem(sk, "available"));
            S.input_key = cJSON_IsTrue(cJSON_GetObjectItem(cJSON_GetObjectItem(o, "inputKey"), "on"));
            S.no_overlay = cJSON_IsFalse(cJSON_GetObjectItem(o, "overlayAvailable"));
            S.no_lg_home_app = cJSON_IsFalse(cJSON_GetObjectItem(o, "lgHomeApp"));
            S.home_trial_available = !cJSON_IsFalse(cJSON_GetObjectItem(o, "trialAvailable"));
            if (r->kind != JOB_POST) {
                snprintf(S.trial_id, sizeof S.trial_id, "%s", jstr(o, "trialId"));
                S.trial_end = S.trial_id[0] ? ((SDL_GetTicks() + (Uint32)(1000 * jnum(o, "trialSeconds"))) | 1) : 0;
            }
            S.piccap = cJSON_IsTrue(cJSON_GetObjectItem(o, "piccap"));
            if (!strcmp(S.home_mode, "redirect") && !S.noflash_active && r->tag == TAG_HOME_SET && r->kind == JOB_POST)
                toast(T("No-flash mode isn\xE2\x80\x99t available on this TV; using standard mode"), 5000);
        }
        cJSON_Delete(o);
        if (r->kind == JOB_POST) {
            S.home_error[0] = 0;
            if (!valid) {
                o = r->body ? cJSON_Parse(r->body) : NULL;
                const char *why = o ? jstr(o, "errorText") : "";
                if (why[0]) text_fmt(S.home_error, sizeof S.home_error, T("Couldn\xE2\x80\x99t change the setting: %s"), why);
                else
                    text_fmt(S.home_error, sizeof S.home_error, "%s",
                             T("Couldn\xE2\x80\x99t change the setting: the service didn\xE2\x80\x99t answer"));
                cJSON_Delete(o);
                toast(S.home_error, 6000);
                S.home_welcome_next = 0;
            }
            /* Always read back the actual state, including partial failures and a restored default. */
            net_get_json("/api/home", r->tag, 0, 0);
        } else if (r->tag == TAG_HOME && valid && !S.home_pending && S.trial_id[0] && S.sheet.page != PAGE_TRIAL) {
            S.trial_welcome = !S.onboarded;
            if (S.trial_welcome) S.welcome = WELCOME_HOME;
            design_page(PAGE_TRIAL, 0);
        } else if (r->tag != TAG_HOME || (valid && S.sheet.page == PAGE_TRIAL && !S.trial_id[0] && !S.home_pending)) {
            if (r->tag == TAG_HOME_SET) S.home_pending = 0;
            if (!valid) {
                S.home_welcome_next = 0;
                toast(S.home_error[0] ? S.home_error :
                      T("Couldn\xE2\x80\x99t refresh Home settings. Open Settings again to retry."), 6000);
            } else if (S.trial_id[0]) {
                if (S.home_welcome_next) S.trial_welcome = 1;
                S.home_welcome_next = 0;
                design_page(PAGE_TRIAL, 0);
            } else if (S.sheet.open && S.sheet.page == PAGE_TRIAL) {
                if (S.trial_welcome) welcome_next();
                else settings_page(PAGE_HOME, 0);
                S.trial_welcome = 0;
            } else if (S.sheet.open && S.sheet.page == PAGE_HOME_CHOICE) {
                settings_page(PAGE_HOME, 0);
            } else if (S.home_welcome_next) {
                S.home_welcome_next = 0;
                if (S.sheet.open && S.sheet.page == PAGE_WELCOME) welcome_next();
            }
        }
        if (valid && r->kind != JOB_POST && S.sheet.open && (S.sheet.page == PAGE_HOME || S.sheet.page == PAGE_ADVANCED || S.sheet.page == PAGE_WELCOME ||
            (S.sheet.page == PAGE_MAIN && S.sheet.cat_page[S.sheet.cat] == PAGE_HOME))) {
            int index = S.sheet.index, parent_index = S.sheet.parent_index;
            settings_page(S.sheet.page, S.sheet.page == PAGE_MAIN ? S.sheet.cat : index);
            S.sheet.parent_index = parent_index;
        }
        break;
    }
    case TAG_ACCESS:
    case TAG_PREFS:
        if (r->generation != S.people.mine) break; /* (of whoever was in use before) */
        if (r->tag == TAG_ACCESS) S.access_pending = 0;
        if (r->status == 200) {
            cJSON *o = cJSON_Parse(r->body);
            S.sounds_off = o && cJSON_IsFalse(cJSON_GetObjectItem(o, "sounds"));
            snd_enable(!S.sounds_off);
            S.reduce_motion = o && cJSON_IsTrue(cJSON_GetObjectItem(o, "reduceMotion"));
            S.reduce_transparency = o && cJSON_IsTrue(cJSON_GetObjectItem(o, "reduceTransparency"));
            S.cc_blur_video = o && cJSON_IsTrue(cJSON_GetObjectItem(o, "ccBlurVideo"));
            S.people.no_choice = o && cJSON_IsFalse(cJSON_GetObjectItem(o, "chooseProfile"));
            S.inputs_off = !(o && cJSON_IsTrue(cJSON_GetObjectItem(o, "inputsRow")));
            S.inputs_grid = o && cJSON_IsTrue(cJSON_GetObjectItem(o, "inputsGrid"));
            if (S.napps) inputs_rebuild(), rebuild_items_keep(); /* (turned off or on in Settings, maybe over another app) */
            double dm = jnum(o, "dimMinutes"), om = jnum(o, "offMinutes"); /* -1: never */
            S.idle_dim_ms = dm > 0 ? (Uint32)(dm * 60000) : dm < 0 ? IDLE_NEVER : 0;
            S.idle_off_ms = om > 0 ? (Uint32)(om * 60000) : om < 0 ? IDLE_NEVER : 0;
            int c24 = o && cJSON_IsTrue(cJSON_GetObjectItem(o, "clock24"));
            if (c24 != S.clock24) S.clock24 = c24, S.clock_min = -1;
            S.orbit_off = o && cJSON_IsFalse(cJSON_GetObjectItem(o, "pixelShift"));
            if (S.orbit_off) r_set_offset(0, 0);
            int vivid = o && cJSON_IsFalse(cJSON_GetObjectItem(o, "calmColours"));
            if (vivid != S.vivid_covers) { /* (changed in Settings over another app: covers are made from the icons) */
                S.vivid_covers = vivid;
                request_icons();
            }
            S.shelf_still = o && cJSON_IsFalse(cJSON_GetObjectItem(o, "shelfTurns"));
            S.artless_trending = o && !strcmp(jstr(o, "appsWithoutArtwork"), "trending");
            S.wall_minutes = (int)jnum(o, "wallpaperMinutes");
            const char *details = o ? jstr(o, "topShelfDetails") : "";
            int was_details = S.shelf_details;
            shelf_set_details(!strcmp(details, "off") ? SHELF_DETAILS_OFF :
                              !strcmp(details, "compact") ? SHELF_DETAILS_COMPACT : SHELF_DETAILS_FULL);
            const char *look = o ? jstr(o, "iconLook") : "";
            S.icon_look = !strcmp(look, "dark") ? LOOK_DARK : !strcmp(look, "clear") ? LOOK_CLEAR : !strcmp(look, "tinted") ? LOOK_TINTED : LOOK_DEFAULT;
            const char *tint = o ? jstr(o, "iconTint") : "";
            S.icon_tint = TINT_INDIGO;
            for (int i = 0; i < NTINTS; i++)
                if (!strcasecmp(tint, TINTS[i].name)) S.icon_tint = i;
            access_read(o);
            recs_parse(o);
            if (r->tag == TAG_ACCESS && S.sheet.open) {
                if (S.sheet.page == PAGE_PRESETS) settings_page(PAGE_ACCESS, 0);
                else if (S.sheet.page >= PAGE_TEXT && S.sheet.page <= PAGE_AUDIO)
                    access_page(S.sheet.page, S.sheet.index);
            }
            cJSON_Delete(o);
            if (((r->tag != TAG_ACCESS && r->kind == JOB_POST) || was_details == SHELF_DETAILS_OFF) && S.shelf_details != SHELF_DETAILS_OFF) {
                App *a = shelf_app();
                if (a && !media_source(a)) a->feat_refresh = 1;
                else rail_request(SRC_STREMIO);
            }
        } else if (r->kind == JOB_POST) {
            cJSON *error = r->body ? cJSON_Parse(r->body) : NULL;
            const char *reason = jstr(error, "errorText");
            toast(*reason ? reason : r->tag == TAG_ACCESS ? T("Couldn’t save this accessibility setting") :
                  T("Couldn\xE2\x80\x99t save Top Shelf Details"), 3500);
            cJSON_Delete(error);
            prefs_ask();
        }
        break;
    case TAG_RECS: /* Hide (or Show) Recommendations saved: that app's Top Shelf asks again; not saved: the service's list */
        if (r->generation != S.people.mine) break;
        if (r->status == 200) {
            cJSON *o = cJSON_Parse(r->body);
            if (o) recs_parse(o);
            cJSON_Delete(o);
            App *a = app_by_id(S.recs_app);
            if (a) a->feat_refresh = 1;
        } else {
            toast(T("Couldn\xE2\x80\x99t save that"), 3500);
            prefs_ask();
        }
        break;
    case TAG_ACCOUNTS:
        on_accounts(r);
        break;
    case TAG_MEDIA_LINK:
    case TAG_MEDIA_STATUS: /* Stremio, Jellyfin and Plex sign-in */
        on_media_signin(r);
        break;
    case TAG_YOUTUBE_LINK:
    case TAG_YOUTUBE_STATUS:
        on_youtube_signin(r);
        break;
    case TAG_SO_PAIR:
    case TAG_SO_STATUS:
    case TAG_SO_CODE: /* Stremio Origin's pairing */
        on_origin(r);
        break;
    case TAG_TRAKT_LINK:
    case TAG_TRAKT_STATUS:
        on_trakt_signin(r);
        break;
    case TAG_KEYS:
        on_keys(r);
        break;
    case TAG_KEYS_STATUS:
        on_keys_status(r);
        break;
    case TAG_WALLPAPER:
        on_wallpaper(r);
        break;
    case TAG_WALL:
        return wall_picture(r);
    case TAG_WALL_NEXT:
        on_wall_next(r);
        break;
    case TAG_ICON:
        if (r->index < 0 || r->index >= S.napps || r->generation != S.apps[r->index].icon_gen) return 0; /* (an old slot's) */
        {
            App *a = &S.apps[r->index];
            if (r->prep) icon_apply(a, r->prep); /* (worked out as it arrived: prepare_icon) */
            else if (r->rgba) make_logo(a, r->rgba, r->w, r->h); /* already shrunk to ICON_FIT while decoding */
            a->icon_state = r->rgba ? 2 : 3;
        }
        return app_shown(r->index); /* one off screen redraws nothing */
    case TAG_ART:
        if (r->generation != S.generation || r->index < 0 || r->index >= S.napps) return 0;
        {
            App *a = &S.apps[r->index];
            tex_free(&a->art_tex);
            a->art_tex = result_tex(r);
            a->art_state = a->art_tex ? 2 : 3; /* on show already: it fades in over the glow */
        }
        break;
    case TAG_QR:
        if (r->generation != S.qr_gen || !S.sheet.open || !S.sheet_qr_s || !r->rgba) return 0;
        qr_ink(r->rgba, r->w, r->h);
        tex_free(&S.sheet_qr);
        S.sheet_qr = r_tex(r->rgba, r->w, r->h);
        break;
    case TAG_RAIL_LOGO:
    case TAG_RAIL_BG:
        if (r->generation != S.rail_generation || r->index < 0 || r->index >= S.nrail) return 0;
        {
            RailItem *it = &S.rail[r->index];
            Tex *t = result_tex(r);
            int state = t ? 2 : r->status == 503 || !r->status ? 4 : 3; /* (503: not now, images.c; 0: the service didn't answer) */
            if (state == 2) S.pics_tries = 0;
            if (state == 4) pics_wait();
            if (r->tag == TAG_RAIL_LOGO) {
                tex_free(&it->logo_tex);
                it->logo_tex = t, it->logo_state = state, it->lw = r->w, it->lh = r->h;
            } else {
                tex_free(&it->bg_tex);
                it->bg_tex = t, it->bg_state = state;
            }
        }
        break;
    case TAG_RESUME: /* the launch's answer */
        if (r->status != 200) { /* the title's not known (it has left the list since the card came): OK as on any card */
            if (!S.offscreen) launch(S.resume_app, S.resume_hint); /* (not over what you've opened meanwhile) */
            break;
        }
        /* fall through */
    case TAG_LAUNCH:
        if (r->status != 200 || (r->body && strstr(r->body, "\"returnValue\":false"))) {
            S.away = 0;
            S.launching = 0;
            if (S.recents.zooming) sw_reset();
            toast(T("Couldn\xE2\x80\x99t open that app"), 3500);
        }
        break;
    }
    return 1;
}

/* Accessibility. The service owns saved preferences. The live layout changes only on its reply. */
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include "home.h"

static const char *const keys[] = { "standard", "read", "calm", "navigate", "custom" };
static const char *const names[] = { TN("Standard"), TN("Easy to Read"), TN("Calm"), TN("Easy to Navigate"), TN("Custom") };

const char *preset_name(int i) { return T(names[i >= 0 && i <= 4 ? i : 0]); }

enum { SIZE, CONTRAST, OPAQUE, NAMES, COUNT, FOCUS, MOTION, ROTATION, HOLD, REPEAT, SPEED, POINTER, SOUND, SPEECH, HINTS };

static int yes(cJSON *o, const char *key) { return cJSON_IsTrue(cJSON_GetObjectItem(o, key)); }

void access_read(cJSON *o)
{
    int raw_size = (int)jnum(o, "largeText"), raw_cols = (int)jnum(o, "columns");
    int size = raw_size == 1 || raw_size == 2 ? raw_size : 0;
    int cols = raw_cols == 4 || raw_cols == 5 ? raw_cols : 6;
    int hold = (int)jnum(o, "holdMs"), speed = (int)jnum(o, "pointerSpeed");
    int names = yes(o, "showNames");
    if (COLS != cols || S.large_text != size || S.show_names != names) {
        for (int i = 0; i < S.napps; i++) {
            tex_free(&S.apps[i].label);
            if (S.large_text != size) tex_free(&S.apps[i].big);
        }
        S.clock_min = -1;
    }
    int resized = S.large_text != size;
    S.large_text = size;
    if (resized) cc_text_size();
    S.columns = cols;
    S.high_contrast = yes(o, "highContrast");
    S.strong_focus = yes(o, "strongFocus");
    S.show_names = names;
    S.hold_ms = hold == 450 || hold == 1000 ? hold : LONG_PRESS_MS;
    S.slow_repeat = yes(o, "slowRepeat");
    S.pointer_speed = speed == -1 || speed == 1 ? speed : 0;
    S.pointer_off = yes(o, "pointerOff");
    S.hide_hints = yes(o, "hideHints");
    S.spoken = yes(o, "spoken");
    S.preset = 0;
    for (int i = 1; i <= 4; i++) if (!strcmp(keys[i], jstr(o, "accessibilityPreset"))) S.preset = i;
}

static void option(const char *name, const char *value, int arg)
{
    settings_row(name, value, ACT_ACCESS_STEP, arg, 0, 0);
}

static void toggle(const char *name, int on, int arg) { option(name, on ? T("On") : T("Off"), arg); }

void access_page(int page, int index)
{
    static const char *const titles[] = { TN("Text & Display"), TN("Focus"), TN("Motion"), TN("Remote Controls"), TN("Audio & Hints") };
    if (page < PAGE_TEXT || page > PAGE_AUDIO) return;
    sheet_open(T(titles[page - PAGE_TEXT]));
    S.sheet.page = page;
    S.sheet.wide = 1;
    S.sheet.parent = PAGE_ACCESS;
    S.sheet.parent_index = page - PAGE_TEXT + 1;
    switch (page) {
    case PAGE_TEXT: {
        char count[8];
        snprintf(count, sizeof count, "%d", COLS);
        option(T("Text size"), S.large_text == 2 ? T("Extra Large") : S.large_text ? T("Large") : T("Standard"), SIZE);
        toggle(T("High contrast"), S.high_contrast, CONTRAST);
        toggle(T("Reduce Transparency"), S.reduce_transparency, OPAQUE);
        option(T("Show app names"), S.show_names ? T("Always") : T("On focus"), NAMES);
        option(T("Apps per row"), count, COUNT);
        break;
    }
    case PAGE_FOCUS:
        sheet_body(T("A strong outline makes the selected app or button easier to find."));
        option(T("Focus highlight"), S.strong_focus ? T("Strong") : T("Standard"), FOCUS);
        break;
    case PAGE_MOTION:
        toggle(T("Reduce Motion"), S.reduce_motion, MOTION);
        toggle(T("Rotate Top Shelf"), !S.shelf_still, ROTATION);
        break;
    case PAGE_MOTOR:
        option(T("Hold OK"), HOLD_MS == 450 ? T("Short") : HOLD_MS == 1000 ? T("Long") : T("Standard"), HOLD);
        toggle(T("Slow button repeat"), S.slow_repeat, REPEAT);
        option(T("Pointer sensitivity"), S.pointer_speed < 0 ? T("Low") : S.pointer_speed ? T("High") : T("Standard"), SPEED);
        toggle(T("Use pointer"), !S.pointer_off, POINTER);
        break;
    case PAGE_AUDIO:
        sheet_body(T("Spoken guidance uses the TV’s Audio Guidance setting."));
        toggle(T("Focus sounds"), !S.sounds_off, SOUND);
        toggle(T("Spoken guidance"), S.spoken, SPEECH);
        toggle(T("On-screen tips"), !S.hide_hints, HINTS);
        break;
    }
    if (index >= 0 && index < S.sheet.n) S.sheet.index = index;
}

static void save(cJSON *o)
{
    char *body = cJSON_PrintUnformatted(o);
    if (body) {
        S.access_pending = 1;
        net_post_for("/api/prefs", body, TAG_ACCESS, 0, S.people.mine);
        free(body);
    }
    cJSON_Delete(o);
}

void access_change(Action act, int arg, int dir)
{
    if (S.access_pending) return;
    if (act == ACT_PRESET && arg == 4) { settings_page(PAGE_ACCESS, 1); return; }
    int back = dir < 0;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "accessibilityPreset", act == ACT_PRESET ? keys[arg] : "custom");
    if (act == ACT_PRESET) {
        int read = arg == 1, calm = arg == 2, nav = arg == 3;
        cJSON_AddNumberToObject(o, "largeText", read);
        cJSON_AddNumberToObject(o, "columns", read ? 4 : nav ? 5 : 6);
        cJSON_AddBoolToObject(o, "highContrast", read);
        cJSON_AddBoolToObject(o, "showNames", read || nav);
        cJSON_AddBoolToObject(o, "strongFocus", read || nav);
        cJSON_AddBoolToObject(o, "reduceMotion", calm);
        cJSON_AddBoolToObject(o, "reduceTransparency", calm || read);
        cJSON_AddBoolToObject(o, "shelfTurns", !calm);
        cJSON_AddBoolToObject(o, "slowRepeat", nav);
        cJSON_AddNumberToObject(o, "holdMs", nav ? 1000 : LONG_PRESS_MS);
        cJSON_AddNumberToObject(o, "pointerSpeed", nav ? -1 : 0);
        cJSON_AddBoolToObject(o, "pointerOff", 0);
        cJSON_AddBoolToObject(o, "hideHints", 0);
    } else switch (arg) {
    case SIZE: cJSON_AddNumberToObject(o, "largeText", (S.large_text + (back ? 2 : 1)) % 3); break;
    case COUNT: cJSON_AddNumberToObject(o, "columns", back ? (COLS == 6 ? 4 : COLS + 1) : (COLS == 4 ? 6 : COLS - 1)); break;
    case HOLD:
        cJSON_AddNumberToObject(o, "holdMs", back
            ? (HOLD_MS == 450 ? 1000 : HOLD_MS == 1000 ? LONG_PRESS_MS : 450)
            : (HOLD_MS == 450 ? LONG_PRESS_MS : HOLD_MS == 1000 ? 450 : 1000));
        break;
    case SPEED:
        cJSON_AddNumberToObject(o, "pointerSpeed", back
            ? (S.pointer_speed == -1 ? 1 : S.pointer_speed - 1)
            : (S.pointer_speed == 1 ? -1 : S.pointer_speed + 1));
        break;
    case CONTRAST: cJSON_AddBoolToObject(o, "highContrast", !S.high_contrast); break;
    case OPAQUE: cJSON_AddBoolToObject(o, "reduceTransparency", !S.reduce_transparency); break;
    case NAMES: cJSON_AddBoolToObject(o, "showNames", !S.show_names); break;
    case FOCUS: cJSON_AddBoolToObject(o, "strongFocus", !S.strong_focus); break;
    case MOTION: cJSON_AddBoolToObject(o, "reduceMotion", !S.reduce_motion); break;
    case ROTATION: cJSON_AddBoolToObject(o, "shelfTurns", S.shelf_still); break;
    case REPEAT: cJSON_AddBoolToObject(o, "slowRepeat", !S.slow_repeat); break;
    case POINTER: cJSON_AddBoolToObject(o, "pointerOff", !S.pointer_off); break;
    case SOUND: cJSON_AddBoolToObject(o, "sounds", S.sounds_off); break;
    case SPEECH: cJSON_AddBoolToObject(o, "spoken", !S.spoken); break;
    case HINTS: cJSON_AddBoolToObject(o, "hideHints", !S.hide_hints); break;
    default: cJSON_Delete(o); return;
    }
    save(o);
}

#define SPEAK_DEBOUNCE_MS 150
static char speak_seen[512], speak_queued[512];
static int speak_last_page;

void access_speak_reset(void)
{
    speak_seen[0] = speak_queued[0] = 0;
    speak_last_page = 0;
    S.speak_due = 0;
}

void access_speak(void)
{
    int page = S.sheet.open ? S.sheet.page : 0;
    char value[256];
    if (!S.spoken || S.offscreen) { access_speak_reset(); return; }
    const char *text = "";
    if (S.sheet.open) {
        if (S.sheet.side) text = category_name(S.sheet.cat);
        else if (S.sheet.index >= 0 && S.sheet.index < S.sheet.n) text = S.sheet.it[S.sheet.index].spoken;
    } else if (S.cc.open) {
        int i = S.cc.list_index;
        if (S.cc.on_tabs) text = S.cc.tab == CC_PEOPLE ? T("Profiles") : S.cc.tab == CC_WATCHING ? T("Continue Watching") : T("Control Center");
        else if (S.cc.list == CC_LIST_WATCHING) text = T("Continue Watching");
        else if (S.cc.list == CC_LIST_PEOPLE) text = i < S.people.n ? S.people.who[i].name : T("Add Profile");
        else if (S.cc.list == 1 && i >= 0 && i < S.cc.nmodes) text = S.cc.modes[i].name;
        else if (S.cc.list == 2 && i >= 0 && i < S.cc.ninputs) text = S.cc.inputs[i].name;
        else if (S.cc.list == 3 && i >= 0 && i < S.cc.gal_n) text = S.cc.cat[S.cc.gal_cat[i]].title;
        else if (!S.cc.list && S.cc.index >= 0 && S.cc.index < S.cc.n) {
            CCItem *it = &S.cc.it[S.cc.index];
            text = it->name_s[0] ? it->name_s : it->title_s;
            if (it->value_s[0]) {
                text_fmt(value, sizeof value, "%s, %s", text, it->value_s);
                text = value;
            }
        } else if (!S.cc.list && S.cc.editing && S.cc.index == S.cc.n) {
            text = T("Add a Control");
        } else if (!S.cc.list && S.cc.editing && S.cc.index == S.cc.n + 1) {
            text = T("Reset");
        }
    } else if (S.recents.open) {
        if (S.people.choosing) text = choose_says();
        else if (S.watch.on) text = watch_says();
        else if (S.recents.close_all) text = T("Close All");
        else if (S.recents.index >= 0 && S.recents.index < S.recents.n) {
            App *a = app_by_id(S.recents.c[S.recents.index].id);
            if (a) text = a->title;
        }
    } else if (S.zone == ZONE_RAIL && S.rail_index >= 0 && S.rail_index < S.nrail) {
        text = S.rail[S.rail_index].name;
    } else if (S.zone == ZONE_TOP) {
        text = T("Control Center");
        if (people_on()) { /* and who's in use */
            text_fmt(value, sizeof value, "%s, %s", text, people_name());
            text = value;
        }
    } else if (S.zone == ZONE_INPUTS && S.input_index >= 0 && S.input_index < S.ninputs) { /* the inputs' row (inputs.c) */
        App *a = &S.apps[S.inputs[S.input_index]];
        text = a->title;
        if (a->device[0]) {
            text_fmt(value, sizeof value, "%s, %s", a->title, a->device);
            text = value;
        }
    }
    else if (S.zone == ZONE_GRID && S.focus >= 0 && S.focus < S.nitems) {
        App *a = item_app(S.focus);
        text = a ? a->title : T("Hidden Apps");
    }
    Uint32 now = SDL_GetTicks();
    int entering = page != speak_last_page;
    if (entering || strcmp(text, speak_seen)) {
        speak_last_page = page;
        text_fmt(speak_seen, sizeof speak_seen, "%s", text);
        speak_queued[0] = 0;
        S.speak_due = 0;
        if (*text) {
            if (entering && page && !S.sheet.side) {
                const char *heading = S.sheet.split ? category_name(S.sheet.cat) : S.sheet.heading;
                if (*heading && strcmp(heading, text)) text_fmt(speak_queued, sizeof speak_queued, "%s. ", heading);
            }
            append(speak_queued, sizeof speak_queued, text);
            if (S.sheet.open && S.sheet.index >= 0 && S.sheet.index < S.sheet.n &&
                (page == PAGE_WELCOME || page >= PAGE_GUIDE)) {
                char extra[512] = "";
                design_speech(extra, sizeof extra, entering);
                if (*extra) {
                    append(speak_queued, sizeof speak_queued, ". ");
                    append(speak_queued, sizeof speak_queued, extra);
                }
            }
            /* Wait for focus to settle before posting to TTS, matching ControlCenterView.qml. */
            S.speak_due = (now + SPEAK_DEBOUNCE_MS) | 1;
        }
    }
    if (!S.speak_due || (Sint32)(now - S.speak_due) < 0) return;
    S.speak_due = 0;
    if (!speak_queued[0]) return;
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "text", speak_queued);
    speak_queued[0] = 0;
    char *body = cJSON_PrintUnformatted(o);
    if (body) net_post("/api/speak", body, 0);
    free(body);
    cJSON_Delete(o);
}

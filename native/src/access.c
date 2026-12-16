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
    int size = (int)jnum(o, "largeText"), cols = (int)jnum(o, "columns");
    int hold = (int)jnum(o, "holdMs"), speed = (int)jnum(o, "pointerSpeed");
    if (S.columns != cols || S.large_text != size || S.show_names != yes(o, "showNames")) {
        for (int i = 0; i < S.napps; i++) {
            tex_free(&S.apps[i].label);
            if (S.large_text != size) tex_free(&S.apps[i].big);
        }
        S.clock_min = -1;
    }
    S.large_text = size == 1 || size == 2 ? size : 0;
    S.columns = cols == 4 || cols == 5 ? cols : 6;
    S.high_contrast = yes(o, "highContrast");
    S.strong_focus = yes(o, "strongFocus");
    S.show_names = yes(o, "showNames");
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
        net_post("/api/prefs", body, TAG_ACCESS);
        free(body);
    }
    cJSON_Delete(o);
}

void access_change(Action act, int arg)
{
    if (S.access_pending) return;
    if (act == ACT_PRESET && arg == 4) { settings_page(PAGE_ACCESS, 1); return; }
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
    } else switch (arg) {
    case SIZE: cJSON_AddNumberToObject(o, "largeText", (S.large_text + 1) % 3); break;
    case COUNT: cJSON_AddNumberToObject(o, "columns", COLS == 4 ? 6 : COLS - 1); break;
    case HOLD: cJSON_AddNumberToObject(o, "holdMs", HOLD_MS == 450 ? LONG_PRESS_MS : HOLD_MS == 1000 ? 450 : 1000); break;
    case SPEED: cJSON_AddNumberToObject(o, "pointerSpeed", S.pointer_speed == 1 ? -1 : S.pointer_speed + 1); break;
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
    case HINTS: cJSON_AddBoolToObject(o, "hideHints", S.hide_hints); break;
    default: cJSON_Delete(o); return;
    }
    save(o);
}

void access_speak(void)
{
    static char previous[512];
    static int last_page;
    int page = S.sheet.open ? S.sheet.page : 0;
    char value[256];
    if (!S.spoken || S.offscreen) { previous[0] = 0; last_page = 0; return; }
    const char *text = "";
    if (S.sheet.open) {
        if (S.sheet.side) text = category_name(S.sheet.cat);
        else if (S.sheet.index >= 0 && S.sheet.index < S.sheet.n) text = S.sheet.it[S.sheet.index].spoken;
    } else if (S.cc.open) {
        int i = S.cc.list_index;
        if (S.cc.list == 1 && i >= 0 && i < S.cc.nmodes) text = S.cc.modes[i].name;
        else if (S.cc.list == 2 && i >= 0 && i < S.cc.ninputs) text = S.cc.inputs[i].name;
        else if (S.cc.list == 3 && i >= 0 && i < S.cc.gal_n) text = S.cc.cat[S.cc.gal_cat[i]].title;
        else if (!S.cc.list && S.cc.index >= 0 && S.cc.index < S.cc.n) {
            CCItem *it = &S.cc.it[S.cc.index];
            text = it->name_s[0] ? it->name_s : it->title_s;
            if (it->value_s[0]) {
                text_fmt(value,sizeof value,"%s, %s", text,it->value_s);
                text = value;
            }
        }
    } else if (S.recents.open) {
        if (S.recents.close_all) text = T("Close All");
        else if (S.recents.index >= 0 && S.recents.index < S.recents.n) {
            App *a = app_by_id(S.recents.c[S.recents.index].id);
            if (a) text = a->title;
        }
    } else if (S.zone == ZONE_RAIL && S.rail_index >= 0 && S.rail_index < S.nrail) {
        text = S.rail[S.rail_index].name;
    } else if (S.zone == ZONE_TOP) text = T("Control Center");
    else if (S.zone == ZONE_GRID) {
        App *a = item_app(S.focus);
        if (a) text = a->title;
    }
    int entering = page != last_page;
    if (!entering && !strcmp(text, previous)) return;
    last_page = page;
    text_fmt(previous, sizeof previous, "%s", text);
    if (!*text) return;
    char line[512] = "";
    if (entering && page && !S.sheet.side) {
        const char *heading = S.sheet.split ? category_name(S.sheet.cat) : S.sheet.heading;
        if (*heading && strcmp(heading, text)) text_fmt(line,sizeof line,"%s. ",heading);
    }
    append(line,sizeof line,text);
    if (S.sheet.open && S.sheet.index >= 0 && S.sheet.index < S.sheet.n &&
        (page == PAGE_WELCOME || page >= PAGE_GUIDE)) {
        append(line,sizeof line,". ");
        design_speech(line,sizeof line,entering);
    }
    cJSON *o = cJSON_CreateObject();
    cJSON_AddStringToObject(o, "text", line);
    char *body = cJSON_PrintUnformatted(o);
    if (body) net_post("/api/speak", body, 0);
    free(body);
    cJSON_Delete(o);
}

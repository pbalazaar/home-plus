/* The launcher's preferences: `prefs` in config.json, as Settings sends them. Spoken guidance is the TV's own Audio
 * Guidance wherever the TV says (speech.c). */
#include "state.h"

#include "js.h"
#include "util.h"

#include <stdlib.h>
#include <string.h>

cJSON *prefs_now(void)
{
    cJSON *cfg = config_read();
    cJSON *prefs = speech_effective_prefs(S.speech, cfg);
    cJSON_Delete(cfg);
    return prefs;
}

LangProblem *prefs_set(const cJSON *b)
{
    cJSON *cfg = config_read();
    cJSON *prefs = cJSON_IsObject(js_get(cfg, "prefs")) ? cJSON_Duplicate(js_get(cfg, "prefs"), 1) : cJSON_CreateObject();
    const cJSON *item;
    cJSON_ArrayForEach(item, b) {
        if (item->string) js_set(prefs, item->string, cJSON_Duplicate(item, 1));
    }
    const cJSON *was = js_get(js_get(cfg, "prefs"), "appsWithoutArtwork"), *is = js_get(prefs, "appsWithoutArtwork");
    int artless = (was || is) && !cJSON_Compare(was, is, 1);
    int row = cJSON_IsTrue(js_get(js_get(cfg, "prefs"), "inputsRow")) != cJSON_IsTrue(js_get(prefs, "inputsRow"));
    js_set(cfg, "prefs", prefs);
    LangProblem *err = config_save(cfg);
    if (!err) {
        if (row) emit("apps"); /* the inputs' row on or off: they're listed before the apps, or not */
        if (artless) emit("featured"); /* those apps' Top Shelf: the wallpaper, or what's trending */
        const cJSON *blur = js_get(b, "ccBlurVideo");
        if (cJSON_IsBool(blur)) overlay_set_frame_blur(S.overlay, cJSON_IsTrue(blur)); /* (the panel open now too) */
        if (cJSON_IsFalse(js_get(b, "reduceTransparency")) || cJSON_IsFalse(js_get(b, "highContrast"))) overlay_sync_frames(S.overlay, prefs);
    }
    cJSON_Delete(cfg);
    return err;
}

typedef struct {
    cJSON *changes;
    unsigned turn; /* whose they are (people_turn) */
    PrefsCb cb;
    void *ctx;
} Save;

static void saved(Save *s, const LangProblem *why, int superseded)
{
    LangProblem *err = NULL;
    if (!why && !superseded && s->turn == people_turn()) why = err = prefs_set(s->changes);
    s->cb(why ? NULL : prefs_now(), why, s->ctx);
    problem_free(err);
    cJSON_Delete(s->changes);
    free(s);
}

/* (superseded: turned off again while its sample was starting, so nothing's saved) */
static void on_spoken(int err, const LangProblem *why, int superseded, void *ctx)
{
    (void)err;
    saved(ctx, why, superseded);
}

void prefs_save(const cJSON *changes, PrefsCb cb, void *ctx)
{
    Save *s = calloc(1, sizeof *s);
    s->changes = cJSON_Duplicate(changes, 1);
    s->turn = people_turn();
    s->cb = cb;
    s->ctx = ctx;
    const cJSON *spoken = js_get(changes, "spoken");
    if (!cJSON_IsBool(spoken)) {
        saved(s, NULL, 0);
        return;
    }
    cJSON *cfg = config_read();
    speech_set_spoken(S.speech, cJSON_IsTrue(spoken), cfg, on_spoken, s);
    cJSON_Delete(cfg);
}

/* Someone else's are in use (cfg has them): spoken guidance as they had it, which is the TV's own switch, and the glass of a
 * panel that's open. */
static void spoken_said(int err, const LangProblem *why, int superseded, void *ctx)
{
    if (err && !superseded) log_msg("spoken guidance: %s", problem_message(why));
    emit("prefs");
}

void prefs_leaving(cJSON *cfg)
{
    int tv = speech_tv_audio_guidance(S.speech);
    cJSON *prefs = (cJSON *)js_get(cfg, "prefs");
    if (tv < 0 || (tv == 0 && !js_yes(js_get(prefs, "spoken")))) return;
    if (!cJSON_IsObject(prefs)) js_set(cfg, "prefs", prefs = cJSON_CreateObject());
    js_set(prefs, "spoken", cJSON_CreateBool(tv));
}

void prefs_person(void)
{
    cJSON *cfg = config_read();
    const cJSON *prefs = js_get(cfg, "prefs");
    int tv = speech_tv_audio_guidance(S.speech), spoken = js_yes(js_get(prefs, "spoken"));
    if (tv >= 0 && tv != spoken) speech_set_spoken(S.speech, spoken, cfg, spoken_said, NULL);
    overlay_set_frame_blur(S.overlay, js_yes(js_get(prefs, "ccBlurVideo")));
    overlay_sync_frames(S.overlay, prefs);
    cJSON_Delete(cfg);
}

/* ------------------------------------------------------------------ the Control Center over other apps */

int prefs_want_frames(const cJSON *prefs, void *ctx)
{
    (void)ctx;
    return !js_yes(js_get(prefs, "reduceTransparency")) && !js_yes(js_get(prefs, "highContrast"));
}

static void add_yes(cJSON *o, const cJSON *prefs, const char *key)
{
    cJSON_AddBoolToObject(o, key, js_yes(js_get(prefs, key)));
}

static void add_unless_off(cJSON *o, const cJSON *prefs, const char *key)
{
    cJSON_AddBoolToObject(o, key, !cJSON_IsFalse(js_get(prefs, key)));
}

static void add_number(cJSON *o, const cJSON *prefs, const char *key, int otherwise)
{
    const cJSON *v = js_get(prefs, key);
    cJSON_AddItemToObject(o, key, js_yes(v) ? cJSON_Duplicate(v, 1) : cJSON_CreateNumber(otherwise));
}

cJSON *prefs_for_overlay(const cJSON *prefs, void *ctx)
{
    (void)ctx;
    cJSON *o = cJSON_CreateObject();
    add_yes(o, prefs, "clock24");
    add_yes(o, prefs, "reduceMotion");
    add_yes(o, prefs, "reduceTransparency");
    add_unless_off(o, prefs, "sounds");
    add_unless_off(o, prefs, "shelfTurns");
    add_number(o, prefs, "largeText", 0);
    add_yes(o, prefs, "highContrast");
    add_yes(o, prefs, "strongFocus");
    add_yes(o, prefs, "showNames");
    add_number(o, prefs, "columns", 6);
    add_number(o, prefs, "holdMs", 0);
    add_yes(o, prefs, "slowRepeat");
    add_number(o, prefs, "pointerSpeed", 0);
    add_yes(o, prefs, "pointerOff");
    add_yes(o, prefs, "hideHints");
    cJSON_AddBoolToObject(o, "spoken", speech_enabled_for_prefs(S.speech, prefs));
    const cJSON *preset = js_get(prefs, "accessibilityPreset");
    cJSON_AddItemToObject(o, "accessibilityPreset", js_yes(preset) ? cJSON_Duplicate(preset, 1) : cJSON_CreateString("standard"));
    return o;
}

/* Home+ native service: Control Center quick controls (service/control.js parity). */
#include "control.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "lang.h"
#include "luna_bus.h"
#include "util.h"

#define LUNA_POWER    "luna://com.webos.service.tvpower/power"
#define LUNA_SETTINGS "luna://com.webos.settingsservice"
#define LUNA_TIMER    "luna://com.webos.service.tvReservationAgent/timer/sleep"
#define LUNA_EIM      "luna://com.webos.service.eim"
#define LUNA_CONN     "luna://com.webos.service.connectionmanager"
#define LUNA_APPMGR_C "luna://com.webos.applicationManager"

#define MAX_UNITS 28

typedef struct {
    const char *key;
    const char *name;
} NameMap;

static const char *const SLEEP_STEPS[] = {
    "off", "10", "20", "30", "60", "90", "120", "180", "240"
};
#define NSLEEP ((int)(sizeof SLEEP_STEPS / sizeof SLEEP_STEPS[0]))

static const char *const TOGGLE_OUTPUTS[] = { "tv_speaker", "external_arc" };
#define NTOGGLE ((int)(sizeof TOGGLE_OUTPUTS / sizeof TOGGLE_OUTPUTS[0]))

static const NameMap OUTPUT_NAMES[] = {
    { "tv_speaker",       tn("TV Speakers") },
    { "tv_speakerbar",    tn("TV Speakers") },
    { "external_arc",     "HDMI ARC" },
    { "external_optical", tn("Optical") },
    { "bt_soundbar",      "Bluetooth" },
    { "wisa_speaker",     tn("WiSA Speakers") },
    { "mobile_phone",     tn("Phone") },
    { "lineout",          tn("Line Out") },
    { "builtin_soundbar", tn("Soundbar") },
    { "headphone",        tn("Headphones") },
    { NULL, NULL }
};

static const NameMap PICTURE_NAMES[] = {
    { "normal",               tn("Standard") },
    { "hdrStandard",          tn("Standard") },
    { "dolbyHdrStandard",     tn("Standard") },
    { "vivid",                tn("Vivid") },
    { "hdrVivid",             tn("Vivid") },
    { "dolbyHdrVivid",        tn("Vivid") },
    { "eco",                  tn("Eco") },
    { "hdrEco",               tn("Eco") },
    { "cinema",               tn("Cinema") },
    { "hdrCinema",            tn("Cinema") },
    { "hdrCinemaBright",      tn("Cinema Home") },
    { "dolbyHdrCinemaBright", tn("Cinema Home") },
    { "sports",               tn("Sports") },
    { "photo",                tn("Photo") },
    { "game",                 tn("Game Optimizer") },
    { "hdrGame",              tn("Game Optimizer") },
    { "dolbyHdrGame",         tn("Game Optimizer") },
    { "filmMaker",            tn("Filmmaker Mode") },
    { "hdrFilmMaker",         tn("Filmmaker Mode") },
    { "dolbyHdrCinema",       tn("Filmmaker Mode") },
    { "expert1",              tn("Expert (Bright)") },
    { "expert2",              tn("Expert (Dark)") },
    { "personalized",         tn("Personalized") },
    { "hdrPersonalized",      tn("Personalized") },
    { "dolbyHdrPersonalized", tn("Personalized") },
    { NULL, NULL }
};

static const NameMap SOUND_MODES[] = {
    { "aiSoundPlus", tn("AI Sound Pro") },
    { "aiSound",     tn("AI Sound") },
    { "standard",    tn("Standard") },
    { "movie",       tn("Cinema") },
    { "news",        tn("Clear Voice") },
    { "sports",      tn("Sports") },
    { "music",       tn("Music") },
    { "game",        tn("Game") },
    { NULL, NULL }
};

static const NameMap ENERGY_NAMES[] = {
    { "auto", tn("Auto") },
    { "off",  tn("Off") },
    { "min",  tn("Minimum") },
    { "med",  tn("Medium") },
    { "max",  tn("Maximum") },
    { NULL, NULL }
};

static const NameMap ON_OFF_NAMES[] = {
    { "on",  tn("On") },
    { "off", tn("Off") },
    { NULL, NULL }
};

static const NameMap TONE_MAP_NAMES[] = {
    { "on",   tn("On") },
    { "off",  tn("Off") },
    { "HGIG", "HGIG" },
    { NULL, NULL }
};

static const int BRIGHTNESS_STEPS[] = { 20, 40, 60, 80, 100 };
#define NBRIGHTNESS ((int)(sizeof BRIGHTNESS_STEPS / sizeof BRIGHTNESS_STEPS[0]))

static const char *const ENERGY_SKIP[] = { "screen_off", "screenOff", NULL };

static const struct { const char *id; const char *size; } DEFAULT_LAYOUT[] = {
    { "power",         "large" },
    { "network",       "wide" },
    { "screenOff",     "wide" },
    { "sound",         "wide" },
    { "sleepTimer",    "wide" },
    { "pictureMode",   "wide" },
    { "eyeComfort",    "wide" },
    { "inputs",        "small" },
    { "recents",       "small" },
    { "accessibility", "small" },
    { "settings",      "small" }
};
#define NDEFAULT_LAYOUT ((int)(sizeof DEFAULT_LAYOUT / sizeof DEFAULT_LAYOUT[0]))

typedef enum {
    CAT_BUILTIN = 0,
    CAT_SETTING,
    CAT_EXTRA
} CatSource;

typedef struct {
    char *id;
    char *title;
    char *short_title;
    char *kind;
    char *icon;
    char *group;
    char *sizes[4];
    int nsizes;
    int pinned;
    CatSource source;

    /* For CAT_BUILTIN runnable actions ("sleepTimer", "eyeComfort", "sound"). */
    const char *builtin_act;

    /* For CAT_SETTING. */
    const char *category;
    const char *key;
    const NameMap *names;
    const int *steps;
    int nsteps;
    const char *const *skip;
    const char *off_val;

    /* For CAT_EXTRA. */
    void *extra_ctx;
    void (*extra_avail)(void *ctx, ControlBoolCb cb, void *cb_ctx);
    void (*extra_read)(void *ctx, ControlReadCb cb, void *cb_ctx);
    void (*extra_run)(void *ctx, ControlDoneCb cb, void *cb_ctx);
} CatEntry;

struct Control {
    int refcount;
    int alive;
    cJSON *(*read_config)(void *ctx);
    int (*write_config)(const cJSON *cfg, void *ctx);
    void *config_ctx;

    char **used_outputs;
    int used_count;
    int used_cap;

    CatEntry *catalog;
    int catalog_count;
};

/* ------------------------------------------------------------------ helpers */

static const char *map_lookup(const NameMap *map, const char *key)
{
    if (!map || !key) return NULL;
    for (int i = 0; map[i].key; i++) {
        if (strcmp(map[i].key, key) == 0) return map[i].name;
    }
    return NULL;
}

static int size_units(const char *size)
{
    if (!size) return 0;
    if (strcmp(size, "small") == 0) return 1;
    if (strcmp(size, "wide") == 0) return 2;
    if (strcmp(size, "large") == 0) return 4;
    return 0;
}

static int entry_has_size(const CatEntry *e, const char *size)
{
    if (!e || !size) return 0;
    for (int i = 0; i < e->nsizes; i++) {
        if (strcmp(e->sizes[i], size) == 0) return 1;
    }
    return 0;
}

static const CatEntry *find_entry(const Control *ctrl, const char *id, int *out_idx)
{
    if (!ctrl || !id) return NULL;
    for (int i = 0; i < ctrl->catalog_count; i++) {
        if (strcmp(ctrl->catalog[i].id, id) == 0) {
            if (out_idx) *out_idx = i;
            return &ctrl->catalog[i];
        }
    }
    return NULL;
}

static cJSON *ctrl_read_config(const Control *ctrl)
{
    cJSON *cfg = ctrl->read_config ? ctrl->read_config(ctrl->config_ctx) : config_read();
    if (!cfg || !cJSON_IsObject(cfg)) {
        cJSON_Delete(cfg);
        return cJSON_CreateObject();
    }
    return cfg;
}

static void ctrl_write_config(const Control *ctrl, const cJSON *cfg)
{
    if (ctrl->write_config) (void)ctrl->write_config(cfg, ctrl->config_ctx);
    else (void)config_write(cfg);
}

static int luna_reply_ok(const cJSON *r)
{
    if (!r || !cJSON_IsObject(r)) return 0;
    return !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));
}

static const char *luna_err_text(const cJSON *r)
{
    if (r) {
        const char *et = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(r, "errorText"));
        if (et && et[0]) return et;
    }
    return "the TV didn't answer";
}

static void ctrl_ref(Control *ctrl)
{
    if (ctrl) ctrl->refcount++;
}

static void ctrl_unref(Control *ctrl)
{
    if (!ctrl) return;
    if (--ctrl->refcount > 0) return;
    for (int i = 0; i < ctrl->used_count; i++) free(ctrl->used_outputs[i]);
    free(ctrl->used_outputs);
    for (int i = 0; i < ctrl->catalog_count; i++) {
        CatEntry *e = &ctrl->catalog[i];
        free(e->id);
        free(e->title);
        free(e->short_title);
        free(e->kind);
        free(e->icon);
        free(e->group);
        for (int j = 0; j < e->nsizes; j++) free(e->sizes[j]);
    }
    free(ctrl->catalog);
    free(ctrl);
}

static int is_toggle_output(const char *out)
{
    for (int i = 0; i < NTOGGLE; i++) {
        if (strcmp(TOGGLE_OUTPUTS[i], out) == 0) return 1;
    }
    return 0;
}

static int has_used_output(const Control *ctrl, const char *out)
{
    for (int i = 0; i < ctrl->used_count; i++) {
        if (strcmp(ctrl->used_outputs[i], out) == 0) return 1;
    }
    return 0;
}

static void add_used_output_mem(Control *ctrl, const char *out)
{
    if (!out || !out[0] || has_used_output(ctrl, out)) return;
    if (ctrl->used_count == ctrl->used_cap) {
        int ncap = ctrl->used_cap ? ctrl->used_cap * 2 : 8;
        char **na = realloc(ctrl->used_outputs, (size_t)ncap * sizeof *na);
        if (!na) return;
        ctrl->used_outputs = na;
        ctrl->used_cap = ncap;
    }
    char *dup = strdup(out);
    if (dup) ctrl->used_outputs[ctrl->used_count++] = dup;
}

static void remember_output(Control *ctrl, const char *out)
{
    if (!ctrl || !out || !out[0]) return;
    if (is_toggle_output(out) || !map_lookup(OUTPUT_NAMES, out) || has_used_output(ctrl, out)) return;
    add_used_output_mem(ctrl, out);
    cJSON *cfg = ctrl_read_config(ctrl);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < ctrl->used_count; i++) {
        cJSON_AddItemToArray(arr, cJSON_CreateString(ctrl->used_outputs[i]));
    }
    cJSON_DeleteItemFromObjectCaseSensitive(cfg, "soundOutputs");
    cJSON_AddItemToObject(cfg, "soundOutputs", arr);
    ctrl_write_config(ctrl, cfg);
    cJSON_Delete(cfg);
}

/* Builds deduplicated list: [...TOGGLE_OUTPUTS, ...used_outputs]. Caller frees array (strings borrowed). */
static const char **build_outputs_list(const Control *ctrl, int *out_n)
{
    int max = NTOGGLE + ctrl->used_count;
    const char **list = malloc((size_t)max * sizeof *list);
    if (!list) { *out_n = 0; return NULL; }
    int n = 0;
    for (int i = 0; i < NTOGGLE; i++) list[n++] = TOGGLE_OUTPUTS[i];
    for (int i = 0; i < ctrl->used_count; i++) {
        int dup = 0;
        for (int j = 0; j < n; j++) {
            if (strcmp(list[j], ctrl->used_outputs[i]) == 0) { dup = 1; break; }
        }
        if (!dup) list[n++] = ctrl->used_outputs[i];
    }
    *out_n = n;
    return list;
}

static const char *next_in_list(const char *const *list, int n, const char *cur)
{
    if (n <= 0) return NULL;
    int idx = -1;
    if (cur) {
        for (int i = 0; i < n; i++) {
            if (strcmp(list[i], cur) == 0) { idx = i; break; }
        }
    }
    return list[(idx + 1) % n];
}

static const char *sleep_step(double left)
{
    if (left <= 0.0) return "off";
    for (int i = 1; i < NSLEEP; i++) {
        if (left <= (double)atoi(SLEEP_STEPS[i])) return SLEEP_STEPS[i];
    }
    return "240";
}

static void json_val_to_str(const cJSON *v, char *buf, size_t cap)
{
    if (!buf || cap == 0) return;
    buf[0] = '\0';
    if (!v) return;
    if (cJSON_IsString(v) && v->valuestring) {
        snprintf(buf, cap, "%s", v->valuestring);
    } else if (cJSON_IsNumber(v)) {
        double d = v->valuedouble;
        if (isfinite(d) && floor(d) == d && d >= -9e15 && d <= 9e15) {
            snprintf(buf, cap, "%lld", (long long)d);
        } else {
            snprintf(buf, cap, "%g", d);
        }
    } else if (cJSON_IsTrue(v)) {
        snprintf(buf, cap, "true");
    } else if (cJSON_IsFalse(v)) {
        snprintf(buf, cap, "false");
    }
}

static double json_to_num(const cJSON *v)
{
    if (!v) return 0.0;
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsString(v) && v->valuestring) return strtod(v->valuestring, NULL);
    return 0.0;
}

/* Safe luna_call_obj wrapper that always invokes cb even if luna_call_obj returns 0. */
static void call_luna_obj(const char *uri, const cJSON *params, LunaCallCb cb, void *ctx)
{
    LunaCallId id = luna_call_obj(uri, params, 0, cb, ctx);
    if (id == 0 && cb) {
        cJSON *err = cJSON_CreateObject();
        cJSON_AddFalseToObject(err, "returnValue");
        cJSON_AddStringToObject(err, "errorText", "the TV didn't answer");
        cb(err, ctx);
        cJSON_Delete(err);
    }
}

/* ------------------------------------------------------------------ describe / settings helpers */

typedef struct {
    int present;
    int usable;
    char **values;
    int nvalues;
} SettingDesc;

static void desc_free(SettingDesc *d)
{
    if (!d) return;
    for (int i = 0; i < d->nvalues; i++) free(d->values[i]);
    free(d->values);
    d->values = NULL;
    d->nvalues = 0;
    d->present = 0;
    d->usable = 0;
}

static void parse_setting_desc(const cJSON *r, SettingDesc *out)
{
    memset(out, 0, sizeof *out);
    if (!luna_reply_ok(r)) return;
    const cJSON *results = cJSON_GetObjectItemCaseSensitive(r, "results");
    if (!cJSON_IsArray(results) || cJSON_GetArraySize(results) < 1) return;
    const cJSON *d = cJSON_GetArrayItem(results, 0);
    if (!cJSON_IsObject(d)) return;

    out->present = 1;
    const cJSON *ui = cJSON_GetObjectItemCaseSensitive(d, "ui");
    out->usable = !(cJSON_IsObject(ui) && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(ui, "active")));

    const cJSON *values = cJSON_GetObjectItemCaseSensitive(d, "values");
    const cJSON *arr = cJSON_IsObject(values) ? cJSON_GetObjectItemCaseSensitive(values, "arrayExt") : NULL;
    if (cJSON_IsArray(arr)) {
        int total = cJSON_GetArraySize(arr);
        if (total > 0) {
            out->values = calloc((size_t)total, sizeof *out->values);
            if (out->values) {
                for (int i = 0; i < total; i++) {
                    const cJSON *m = cJSON_GetArrayItem(arr, i);
                    if (!cJSON_IsObject(m)) continue;
                    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "visible"))) continue;
                    if (!cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(m, "active"))) continue;
                    const char *val = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(m, "value"));
                    if (val) {
                        char *dup = strdup(val);
                        if (dup) out->values[out->nvalues++] = dup;
                    }
                }
            }
        }
    }
}

static cJSON *make_get_settings_params(const char *category, const char *const *keys, int nkeys)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", category);
    cJSON *arr = cJSON_CreateArray();
    for (int i = 0; i < nkeys; i++) cJSON_AddItemToArray(arr, cJSON_CreateString(keys[i]));
    cJSON_AddItemToObject(p, "keys", arr);
    return p;
}

static double parse_sleep_left(const cJSON *r)
{
    if (!luna_reply_ok(r)) return 0.0;
    double mins = json_to_num(cJSON_GetObjectItemCaseSensitive(r, "sleepTimeMinute"));
    double secs = json_to_num(cJSON_GetObjectItemCaseSensitive(r, "sleepTimeSecond"));
    return mins + secs / 60.0;
}

static cJSON *build_inputs_array(const cJSON *eim, const cJSON *apps_resp)
{
    cJSON *list = cJSON_CreateArray();
    int live = 0;
    const cJSON *apps = apps_resp ? cJSON_GetObjectItemCaseSensitive(apps_resp, "apps") : NULL;
    if (cJSON_IsArray(apps)) {
        const cJSON *a = NULL;
        cJSON_ArrayForEach(a, apps) {
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(a, "id"));
            if (id && strcmp(id, "com.webos.app.livetv") == 0) { live = 1; break; }
        }
    }
    if (live) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "appId", "com.webos.app.livetv");
        cJSON_AddStringToObject(it, "label", tr("Live TV"));
        cJSON_AddStringToObject(it, "device", "");
        cJSON_AddTrueToObject(it, "plugged");
        cJSON_AddItemToArray(list, it);
    }
    const cJSON *devs = eim ? cJSON_GetObjectItemCaseSensitive(eim, "devices") : NULL;
    if (cJSON_IsArray(devs)) {
        const cJSON *d = NULL;
        cJSON_ArrayForEach(d, devs) {
            const char *app_id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "appId"));
            if (!app_id || !app_id[0]) continue;
            const char *label = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "label"));
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "id"));
            const char *spd = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(d, "spdProductDescription"));
            int plugged = cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(d, "hdmiPlugIn"));

            cJSON *it = cJSON_CreateObject();
            cJSON_AddStringToObject(it, "appId", app_id);
            cJSON_AddStringToObject(it, "label", (label && label[0]) ? label : (id ? id : ""));
            cJSON_AddStringToObject(it, "device", spd ? spd : "");
            cJSON_AddBoolToObject(it, "plugged", plugged);
            cJSON_AddItemToArray(list, it);
        }
    }
    return list;
}

/* ------------------------------------------------------------------ catalogue construction */

static int push_entry(Control *ctrl, const CatEntry *src)
{
    CatEntry *arr = realloc(ctrl->catalog, (size_t)(ctrl->catalog_count + 1) * sizeof *arr);
    if (!arr) return -1;
    ctrl->catalog = arr;
    CatEntry *dst = &ctrl->catalog[ctrl->catalog_count];
    memset(dst, 0, sizeof *dst);

    dst->id = src->id ? strdup(src->id) : strdup("");
    dst->title = src->title ? strdup(src->title) : strdup("");
    dst->short_title = src->short_title ? strdup(src->short_title) : NULL;
    dst->kind = src->kind ? strdup(src->kind) : strdup("action");
    dst->icon = src->icon ? strdup(src->icon) : strdup("");
    dst->group = src->group ? strdup(src->group) : strdup("");
    dst->nsizes = 0;
    for (int i = 0; i < src->nsizes && i < 4; i++) {
        if (src->sizes[i]) dst->sizes[dst->nsizes++] = strdup(src->sizes[i]);
    }
    dst->pinned = src->pinned;
    dst->source = src->source;
    dst->builtin_act = src->builtin_act;
    dst->category = src->category;
    dst->key = src->key;
    dst->names = src->names;
    dst->steps = src->steps;
    dst->nsteps = src->nsteps;
    dst->skip = src->skip;
    dst->off_val = src->off_val;
    dst->extra_ctx = src->extra_ctx;
    dst->extra_avail = src->extra_avail;
    dst->extra_read = src->extra_read;
    dst->extra_run = src->extra_run;

    ctrl->catalog_count++;
    return 0;
}

static CatEntry make_builtin(const char *id, const char *title, const char *kind,
                             const char *icon, const char *group,
                             const char *s0, const char *s1, int pinned, const char *run_act)
{
    CatEntry e;
    memset(&e, 0, sizeof e);
    e.id = (char *)id;
    e.title = (char *)title;
    e.kind = (char *)kind;
    e.icon = (char *)icon;
    e.group = (char *)group;
    if (s0) e.sizes[e.nsizes++] = (char *)s0;
    if (s1) e.sizes[e.nsizes++] = (char *)s1;
    e.pinned = pinned;
    e.source = CAT_BUILTIN;
    e.builtin_act = run_act;
    return e;
}

static CatEntry make_setting_entry(const char *id, const char *title, const char *short_title,
                                   const char *kind, const char *icon, const char *group,
                                   const char *category, const char *key,
                                   const NameMap *names, const int *steps, int nsteps,
                                   const char *const *skip, const char *off_val)
{
    CatEntry e;
    memset(&e, 0, sizeof e);
    e.id = (char *)id;
    e.title = (char *)title;
    e.short_title = (char *)short_title;
    e.kind = (char *)kind;
    e.icon = (char *)icon;
    e.group = (char *)group;
    e.sizes[0] = (char *)"wide";
    e.sizes[1] = (char *)"small";
    e.nsizes = 2;
    e.source = CAT_SETTING;
    e.category = category;
    e.key = key;
    e.names = names;
    e.steps = steps;
    e.nsteps = nsteps;
    e.skip = skip;
    e.off_val = off_val;
    return e;
}

Control *control_new(const ControlOpts *opts)
{
    Control *ctrl = calloc(1, sizeof *ctrl);
    if (!ctrl) return NULL;
    ctrl->refcount = 1;
    ctrl->alive = 1;
    if (opts) {
        ctrl->read_config = opts->read_config;
        ctrl->write_config = opts->write_config;
        ctrl->config_ctx = opts->config_ctx;
    }

    /* Load remembered sound outputs from config. */
    cJSON *cfg = ctrl_read_config(ctrl);
    const cJSON *saved = cJSON_GetObjectItemCaseSensitive(cfg, "soundOutputs");
    if (cJSON_IsArray(saved)) {
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, saved) {
            const char *s = cJSON_GetStringValue(it);
            if (s && s[0]) add_used_output_mem(ctrl, s);
        }
    }
    cJSON_Delete(cfg);

    /* Built-in catalogue (exact order from service/control.js). */
    CatEntry pre[] = {
        make_builtin("power",       tn("Power Off"),   "action",  "power",     tn("TV"),              "large", "small", 0, NULL),
        make_builtin("screenOff",   tn("Screen Off"),  "action",  "screenOff", tn("TV"),              "wide",  "small", 0, NULL),
        make_builtin("network",     tn("Wi-Fi"),       "opens",   "wifi",      tn("TV"),              "wide",  NULL,    0, NULL),
        make_builtin("sleepTimer",  tn("Sleep Timer"), "stepper", "timer",     tn("TV"),              "wide",  "small", 0, "sleepTimer"),
        make_builtin("inputs",      tn("Inputs"),      "list",    "input",     tn("TV"),              "small", NULL,    0, NULL),
        make_builtin("pictureMode", tn("Picture"),     "list",    "picture",   tn("Picture & Sound"), "wide",  "small", 0, NULL),
        make_builtin("eyeComfort",  tn("Eye Comfort"), "switch",  "eye",       tn("Picture & Sound"), "wide",  "small", 0, "eyeComfort"),
        make_builtin("sound",       tn("Sound"),       "stepper", "sound",     tn("Picture & Sound"), "wide",  "small", 0, "sound"),
        make_setting_entry("soundMode",     tn("Sound Mode"),           NULL,             "stepper", "soundMode",  tn("Picture & Sound"),
                           "sound",   "soundMode",             SOUND_MODES,    NULL,             0,           NULL,        NULL),
        make_setting_entry("brightness",    tn("OLED Brightness"),      tn("Brightness"), "stepper", "brightness", tn("Picture & Sound"),
                           "picture", "backlight",             NULL,           BRIGHTNESS_STEPS, NBRIGHTNESS, NULL,        NULL),
        make_setting_entry("energySaving",  tn("Energy Saving"),        NULL,             "stepper", "energy",     tn("Picture & Sound"),
                           "picture", "energySaving",          ENERGY_NAMES,   NULL,             0,           ENERGY_SKIP, "off"),
        make_setting_entry("gameOptimizer", tn("Game Optimizer"),       NULL,             "switch",  "game",       tn("Picture & Sound"),
                           "other",   "gameOptimization",      ON_OFF_NAMES,   NULL,             0,           NULL,        "off"),
        make_setting_entry("toneMapping",   tn("Dynamic Tone Mapping"), tn("Tone Map"),   "stepper", "hdr",        tn("Picture & Sound"),
                           "picture", "hdrDynamicToneMapping", TONE_MAP_NAMES, NULL,             0,           NULL,        "off")
    };
    for (size_t i = 0; i < sizeof pre / sizeof pre[0]; i++) push_entry(ctrl, &pre[i]);

    /* Extra controls (e.g. ambient.c) join right before Home+ group. */
    if (opts && opts->extra && opts->extra_count > 0) {
        for (int i = 0; i < opts->extra_count; i++) {
            const ControlExtra *ex = &opts->extra[i];
            CatEntry e;
            memset(&e, 0, sizeof e);
            e.id = (char *)ex->id;
            e.title = (char *)ex->title;
            e.short_title = (char *)ex->short_title;
            e.kind = (char *)ex->kind;
            e.icon = (char *)ex->icon;
            e.group = (char *)ex->group;
            for (int j = 0; j < 4 && ex->sizes[j]; j++) e.sizes[e.nsizes++] = (char *)ex->sizes[j];
            e.pinned = ex->pinned;
            e.source = CAT_EXTRA;
            e.extra_ctx = ex->ctx;
            e.extra_avail = ex->available;
            e.extra_read = ex->read;
            e.extra_run = ex->run;
            push_entry(ctrl, &e);
        }
    }

    CatEntry post[] = {
        make_builtin("recents",       tn("Recents"),       "opens", "recents",  "Home+", "small", NULL, 0, NULL),
        make_builtin("accessibility", tn("Accessibility"), "opens", "access",   "Home+", "small", NULL, 0, NULL),
        make_builtin("settings",      tn("Settings"),      "opens", "settings", "Home+", "small", NULL, 1, NULL)
    };
    for (size_t i = 0; i < sizeof post / sizeof post[0]; i++) push_entry(ctrl, &post[i]);

    return ctrl;
}

void control_free(Control *ctrl)
{
    if (!ctrl) return;
    ctrl->alive = 0;
    ctrl_unref(ctrl);
}

/* ------------------------------------------------------------------ layout & clean */

static cJSON *default_layout_json(void)
{
    cJSON *out = cJSON_CreateArray();
    for (int i = 0; i < NDEFAULT_LAYOUT; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", DEFAULT_LAYOUT[i].id);
        cJSON_AddStringToObject(it, "size", DEFAULT_LAYOUT[i].size);
        cJSON_AddItemToArray(out, it);
    }
    return out;
}

cJSON *control_clean(const Control *ctrl, const cJSON *list)
{
    if (!ctrl || !cJSON_IsArray(list)) return default_layout_json();

    int ncat = ctrl->catalog_count;
    unsigned char *seen = calloc((size_t)(ncat > 0 ? ncat : 1), 1);
    if (!seen) return default_layout_json();

    cJSON *out = cJSON_CreateArray();
    int units = 0;
    int seen_settings = 0;

    const cJSON *c = NULL;
    cJSON_ArrayForEach(c, list) {
        if (!cJSON_IsObject(c)) continue;
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "id"));
        int idx = -1;
        const CatEntry *e = find_entry(ctrl, id, &idx);
        if (!e || seen[idx]) continue;

        const char *req_size = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(c, "size"));
        const char *size = entry_has_size(e, req_size) ? req_size : (e->nsizes > 0 ? e->sizes[0] : "small");
        int is_settings = strcmp(e->id, "settings") == 0;
        int reserve = (is_settings || seen_settings) ? 0 : 1;
        if (units + size_units(size) + reserve > MAX_UNITS) continue;

        seen[idx] = 1;
        if (is_settings) seen_settings = 1;
        units += size_units(size);

        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", e->id);
        cJSON_AddStringToObject(it, "size", size);
        cJSON_AddItemToArray(out, it);
    }
    free(seen);

    if (cJSON_GetArraySize(out) == 0) {
        cJSON_Delete(out);
        return default_layout_json();
    }
    if (!seen_settings) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", "settings");
        cJSON_AddStringToObject(it, "size", "small");
        cJSON_AddItemToArray(out, it);
    }
    return out;
}

cJSON *control_layout(const Control *ctrl)
{
    if (!ctrl) return default_layout_json();
    cJSON *cfg = ctrl_read_config(ctrl);
    const cJSON *cc = cJSON_GetObjectItemCaseSensitive(cfg, "controlCenter");
    cJSON *res = control_clean(ctrl, cc);
    cJSON_Delete(cfg);
    return res;
}

/* ------------------------------------------------------------------ state() */

typedef struct {
    int available;
    int on; /* -1 null, 0 false, 1 true */
    char *value;
    char *title;
    char *icon;
} PlacedReading;

typedef struct StateJob StateJob;

typedef struct {
    StateJob *job;
    int idx;
} SlotCtx;

struct StateJob {
    Control *ctrl;
    ControlJsonCb cb;
    void *cb_ctx;
    int pending;
    int phase; /* 0: core + avail, 1: placed reads */

    cJSON *placed; /* cleaned layout array */
    int nplaced;

    /* Core replies */
    cJSON *net;
    cJSON *sound;
    cJSON *sleep_r;
    cJSON *eim;
    cJSON *apps;
    cJSON *pic;
    SettingDesc pic_desc;

    /* Per-catalog availability */
    int *avail;
    SlotCtx *avail_ctxs;

    /* Per-placed reading */
    PlacedReading *readings;
    SettingDesc *read_descs;
    cJSON **read_vals;
    int *read_parts;
    SlotCtx *read_ctxs;
};

static void state_job_free(StateJob *j)
{
    if (!j) return;
    cJSON_Delete(j->placed);
    cJSON_Delete(j->net);
    cJSON_Delete(j->sound);
    cJSON_Delete(j->sleep_r);
    cJSON_Delete(j->eim);
    cJSON_Delete(j->apps);
    cJSON_Delete(j->pic);
    desc_free(&j->pic_desc);
    free(j->avail);
    free(j->avail_ctxs);
    if (j->readings) {
        for (int i = 0; i < j->nplaced; i++) {
            free(j->readings[i].value);
            free(j->readings[i].title);
            free(j->readings[i].icon);
        }
        free(j->readings);
    }
    if (j->read_descs) {
        for (int i = 0; i < j->nplaced; i++) desc_free(&j->read_descs[i]);
        free(j->read_descs);
    }
    if (j->read_vals) {
        for (int i = 0; i < j->nplaced; i++) cJSON_Delete(j->read_vals[i]);
        free(j->read_vals);
    }
    free(j->read_parts);
    free(j->read_ctxs);
    ctrl_unref(j->ctrl);
    free(j);
}

static void state_finish(StateJob *j)
{
    Control *ctrl = j->ctrl;
    if (!ctrl->alive) {
        if (j->cb) j->cb(NULL, "control closed", j->cb_ctx);
        state_job_free(j);
        return;
    }

    const cJSON *sound_s = j->sound ? cJSON_GetObjectItemCaseSensitive(j->sound, "settings") : NULL;
    const char *output = sound_s ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sound_s, "soundOutput")) : NULL;
    const char *earc = sound_s ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(sound_s, "eArcSupport")) : NULL;

    /* Network */
    const cJSON *wifi_obj = j->net ? cJSON_GetObjectItemCaseSensitive(j->net, "wifi") : NULL;
    const char *wifi_st = wifi_obj ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(wifi_obj, "state")) : NULL;
    const char *wifi_name = "";
    if (wifi_st && strcmp(wifi_st, "connected") == 0) {
        const char *ssid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(wifi_obj, "ssid"));
        const char *disp = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(wifi_obj, "displayName"));
        if (ssid && ssid[0]) wifi_name = ssid;
        else if (disp && disp[0]) wifi_name = disp;
        else wifi_name = tr("Wi-Fi");
    }
    const cJSON *wired_obj = j->net ? cJSON_GetObjectItemCaseSensitive(j->net, "wired") : NULL;
    const char *wired_st = wired_obj ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(wired_obj, "state")) : NULL;
    int wired = wired_st && strcmp(wired_st, "connected") == 0;

    const char *net_kind = wifi_name[0] ? "wifi" : (wired ? "wired" : "none");
    const char *net_name = wifi_name[0] ? wifi_name : (wired ? tr("Connected") : tr("Not Connected"));

    remember_output(ctrl, output);
    int noutputs = 0;
    const char **outputs = build_outputs_list(ctrl, &noutputs);

    const char *sound_label = "";
    if (output && strcmp(output, "external_arc") == 0 && earc && strcmp(earc, "on") == 0) {
        sound_label = "HDMI eARC";
    } else if (output && output[0]) {
        const char *mapped = map_lookup(OUTPUT_NAMES, output);
        sound_label = tr(mapped ? mapped : output);
    }

    double left = parse_sleep_left(j->sleep_r);
    char sleep_str[32];
    int sleep_ceil = 0;
    if (left > 0.0) {
        sleep_ceil = (int)ceil(left);
        snprintf(sleep_str, sizeof sleep_str, "%d", sleep_ceil);
    } else {
        snprintf(sleep_str, sizeof sleep_str, "off");
    }

    const cJSON *pic_s = j->pic ? cJSON_GetObjectItemCaseSensitive(j->pic, "settings") : NULL;
    const char *pic_mode = pic_s ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pic_s, "pictureMode")) : NULL;
    const char *eye = pic_s ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pic_s, "eyeComfortMode")) : NULL;
    const char *pic_label = "";
    if (pic_mode && pic_mode[0]) {
        const char *mapped = map_lookup(PICTURE_NAMES, pic_mode);
        pic_label = tr(mapped ? mapped : pic_mode);
    }

    cJSON *st = cJSON_CreateObject();

    /* network */
    cJSON *net_j = cJSON_CreateObject();
    cJSON_AddStringToObject(net_j, "kind", net_kind);
    cJSON_AddStringToObject(net_j, "name", net_name);
    cJSON_AddItemToObject(st, "network", net_j);

    /* sound */
    cJSON *snd_j = cJSON_CreateObject();
    cJSON_AddStringToObject(snd_j, "output", output ? output : "");
    cJSON_AddStringToObject(snd_j, "label", sound_label);
    cJSON *outs_j = cJSON_CreateArray();
    for (int i = 0; i < noutputs; i++) cJSON_AddItemToArray(outs_j, cJSON_CreateString(outputs[i]));
    free(outputs);
    cJSON_AddItemToObject(snd_j, "outputs", outs_j);
    cJSON_AddItemToObject(st, "sound", snd_j);

    /* sleepTimer */
    cJSON_AddStringToObject(st, "sleepTimer", sleep_str);

    /* picture */
    cJSON *pic_j = cJSON_CreateObject();
    cJSON_AddStringToObject(pic_j, "mode", pic_mode ? pic_mode : "");
    cJSON_AddStringToObject(pic_j, "label", pic_label);
    cJSON *modes_j = cJSON_CreateArray();
    for (int i = 0; i < j->pic_desc.nvalues; i++) {
        const char *mid = j->pic_desc.values[i];
        const char *mapped = map_lookup(PICTURE_NAMES, mid);
        cJSON *m = cJSON_CreateObject();
        cJSON_AddStringToObject(m, "id", mid);
        cJSON_AddStringToObject(m, "label", tr(mapped ? mapped : mid));
        cJSON_AddItemToArray(modes_j, m);
    }
    cJSON_AddItemToObject(pic_j, "modes", modes_j);
    cJSON_AddItemToObject(st, "picture", pic_j);

    /* eyeComfort */
    cJSON_AddStringToObject(st, "eyeComfort", eye ? eye : "");

    /* inputs */
    cJSON_AddItemToObject(st, "inputs", build_inputs_array(j->eim, j->apps));

    /* controls (placed) */
    cJSON *ctrls_j = cJSON_CreateArray();
    for (int i = 0; i < j->nplaced; i++) {
        const cJSON *pc = cJSON_GetArrayItem(j->placed, i);
        const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pc, "id"));
        const char *csize = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pc, "size"));
        int cidx = -1;
        const CatEntry *e = find_entry(ctrl, cid, &cidx);
        if (!e) continue;

        int r_avail = 1;
        int r_on = -1;
        const char *r_val = "";
        char *r_val_owned = NULL;
        const char *r_title = NULL;
        const char *r_icon = NULL;

        if (e->source == CAT_BUILTIN) {
            if (strcmp(cid, "network") == 0) {
                r_title = strcmp(net_kind, "wired") == 0 ? tr("Ethernet")
                        : strcmp(net_kind, "wifi") == 0 ? tr("Wi-Fi") : tr("Network");
                r_icon = strcmp(net_kind, "wired") == 0 ? "ethernet" : "wifi";
                r_val = net_name;
                r_on = strcmp(net_kind, "none") != 0 ? 1 : 0;
            } else if (strcmp(cid, "sleepTimer") == 0) {
                if (strcmp(sleep_str, "off") == 0) {
                    r_val = tr("Off");
                    r_on = 0;
                } else {
                    r_val_owned = lang_fmt_dup(tr("%d min"), sleep_ceil);
                    r_val = r_val_owned ? r_val_owned : sleep_str;
                    r_on = 1;
                }
            } else if (strcmp(cid, "sound") == 0) {
                r_val = sound_label;
                r_on = (output && output[0] && strncmp(output, "tv_speaker", 10) != 0) ? 1 : 0;
            } else if (strcmp(cid, "pictureMode") == 0) {
                r_val = pic_label;
            } else if (strcmp(cid, "eyeComfort") == 0) {
                int on = eye && strcmp(eye, "on") == 0;
                r_val = on ? tr("On") : tr("Off");
                r_on = on ? 1 : 0;
            }
        } else {
            const PlacedReading *rd = &j->readings[i];
            r_avail = rd->available;
            r_on = rd->on;
            r_val = rd->value ? rd->value : "";
            r_title = rd->title;
            r_icon = rd->icon;
        }

        int available = j->avail[cidx] && r_avail;
        const char *name = (r_title && r_title[0]) ? r_title : tr(e->title);
        const char *title = e->short_title ? tr(e->short_title) : name;

        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", cid);
        cJSON_AddStringToObject(it, "size", csize);
        cJSON_AddStringToObject(it, "kind", e->kind);
        cJSON_AddStringToObject(it, "icon", r_icon ? r_icon : e->icon);
        cJSON_AddStringToObject(it, "value", available ? r_val : tr("Not Available"));
        if (r_on < 0) cJSON_AddNullToObject(it, "on");
        else cJSON_AddBoolToObject(it, "on", r_on);
        cJSON_AddStringToObject(it, "title", title);
        cJSON_AddStringToObject(it, "name", name);
        cJSON_AddBoolToObject(it, "available", available);
        cJSON_AddItemToArray(ctrls_j, it);

        free(r_val_owned);
    }
    cJSON_AddItemToObject(st, "controls", ctrls_j);

    /* catalog */
    cJSON *cat_j = cJSON_CreateArray();
    for (int i = 0; i < ctrl->catalog_count; i++) {
        const CatEntry *e = &ctrl->catalog[i];
        int is_placed = 0;
        for (int k = 0; k < j->nplaced; k++) {
            const char *pid = cJSON_GetStringValue(
                cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(j->placed, k), "id"));
            if (pid && strcmp(pid, e->id) == 0) { is_placed = 1; break; }
        }
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", e->id);
        cJSON_AddStringToObject(it, "title", tr(e->title));
        cJSON_AddStringToObject(it, "kind", e->kind);
        cJSON_AddStringToObject(it, "icon", e->icon);
        cJSON_AddStringToObject(it, "group", tr(e->group));
        cJSON *sz = cJSON_CreateArray();
        for (int s = 0; s < e->nsizes; s++) cJSON_AddItemToArray(sz, cJSON_CreateString(e->sizes[s]));
        cJSON_AddItemToObject(it, "sizes", sz);
        cJSON_AddBoolToObject(it, "available", j->avail[i] != 0);
        cJSON_AddBoolToObject(it, "placed", is_placed);
        cJSON_AddBoolToObject(it, "pinned", e->pinned != 0);
        cJSON_AddItemToArray(cat_j, it);
    }
    cJSON_AddItemToObject(st, "catalog", cat_j);

    ControlJsonCb cb = j->cb;
    void *cb_ctx = j->cb_ctx;
    state_job_free(j);
    if (cb) cb(st, NULL, cb_ctx);
    else cJSON_Delete(st);
}

static void state_step_done(StateJob *j);

static void on_setting_read_finish(StateJob *j, int pidx)
{
    if (--j->read_parts[pidx] > 0) return;
    const cJSON *pc = cJSON_GetArrayItem(j->placed, pidx);
    const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pc, "id"));
    const CatEntry *e = find_entry(j->ctrl, cid, NULL);
    PlacedReading *rd = &j->readings[pidx];
    const SettingDesc *d = &j->read_descs[pidx];
    const cJSON *s = j->read_vals[pidx] ? cJSON_GetObjectItemCaseSensitive(j->read_vals[pidx], "settings") : NULL;
    const cJSON *v = (e && s) ? cJSON_GetObjectItemCaseSensitive(s, e->key) : NULL;

    if (!e || !d->present || !v) {
        rd->available = 0;
        rd->on = -1;
    } else {
        char raw[128];
        json_val_to_str(v, raw, sizeof raw);
        const char *mapped = map_lookup(e->names, raw);
        rd->available = d->usable;
        rd->value = strdup(tr(mapped ? mapped : raw));
        rd->on = e->off_val ? (strcmp(raw, e->off_val) != 0 ? 1 : 0) : -1;
    }
    state_step_done(j);
}

static void on_setting_read_desc(const cJSON *payload, void *ctx)
{
    SlotCtx *sc = ctx;
    parse_setting_desc(payload, &sc->job->read_descs[sc->idx]);
    on_setting_read_finish(sc->job, sc->idx);
}

static void on_setting_read_val(const cJSON *payload, void *ctx)
{
    SlotCtx *sc = ctx;
    sc->job->read_vals[sc->idx] = payload ? cJSON_Duplicate(payload, 1) : NULL;
    on_setting_read_finish(sc->job, sc->idx);
}

static void on_extra_read(int available, int on, const char *value,
                          const char *title_override, const char *err, void *ctx)
{
    SlotCtx *sc = ctx;
    PlacedReading *rd = &sc->job->readings[sc->idx];
    if (err) {
        const cJSON *pc = cJSON_GetArrayItem(sc->job->placed, sc->idx);
        const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pc, "id"));
        log_msg("control: %s %s", cid ? cid : "?", err);
        rd->available = 0;
        rd->on = -1;
    } else {
        rd->available = available ? 1 : 0;
        rd->on = on;
        rd->value = value ? strdup(value) : NULL;
        rd->title = title_override ? strdup(title_override) : NULL;
    }
    state_step_done(sc->job);
}

static void state_start_reads(StateJob *j)
{
    j->phase = 1;
    j->readings = calloc((size_t)(j->nplaced > 0 ? j->nplaced : 1), sizeof *j->readings);
    j->read_descs = calloc((size_t)(j->nplaced > 0 ? j->nplaced : 1), sizeof *j->read_descs);
    j->read_vals = calloc((size_t)(j->nplaced > 0 ? j->nplaced : 1), sizeof *j->read_vals);
    j->read_parts = calloc((size_t)(j->nplaced > 0 ? j->nplaced : 1), sizeof *j->read_parts);
    j->read_ctxs = calloc((size_t)(j->nplaced > 0 ? j->nplaced : 1), sizeof *j->read_ctxs);

    j->pending = 1; /* guard until all dispatches finish */
    for (int i = 0; i < j->nplaced; i++) {
        j->readings[i].available = 1;
        j->readings[i].on = -1;
        j->read_ctxs[i].job = j;
        j->read_ctxs[i].idx = i;

        const cJSON *pc = cJSON_GetArrayItem(j->placed, i);
        const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pc, "id"));
        const CatEntry *e = find_entry(j->ctrl, cid, NULL);
        if (!e) continue;

        if (e->source == CAT_SETTING) {
            j->pending++;
            j->read_parts[i] = 2;
            const char *k[1] = { e->key };
            cJSON *p1 = make_get_settings_params(e->category, k, 1);
            cJSON *p2 = make_get_settings_params(e->category, k, 1);
            call_luna_obj(LUNA_SETTINGS "/getSystemSettingDesc", p1, on_setting_read_desc, &j->read_ctxs[i]);
            call_luna_obj(LUNA_SETTINGS "/getSystemSettings", p2, on_setting_read_val, &j->read_ctxs[i]);
            cJSON_Delete(p1);
            cJSON_Delete(p2);
        } else if (e->source == CAT_EXTRA && e->extra_read) {
            j->pending++;
            e->extra_read(e->extra_ctx, on_extra_read, &j->read_ctxs[i]);
        }
    }
    state_step_done(j);
}

static void state_step_done(StateJob *j)
{
    if (--j->pending > 0) return;
    if (j->phase == 0) state_start_reads(j);
    else state_finish(j);
}

static void on_state_net(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    j->net = p ? cJSON_Duplicate(p, 1) : NULL;
    state_step_done(j);
}

static void on_state_sound(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    j->sound = p ? cJSON_Duplicate(p, 1) : NULL;
    state_step_done(j);
}

static void on_state_sleep(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    j->sleep_r = p ? cJSON_Duplicate(p, 1) : NULL;
    state_step_done(j);
}

static void on_state_eim(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    j->eim = p ? cJSON_Duplicate(p, 1) : NULL;
    state_step_done(j);
}

static void on_state_apps(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    j->apps = p ? cJSON_Duplicate(p, 1) : NULL;
    state_step_done(j);
}

static void on_state_pic(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    j->pic = p ? cJSON_Duplicate(p, 1) : NULL;
    state_step_done(j);
}

static void on_state_pic_desc(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    parse_setting_desc(p, &j->pic_desc);
    state_step_done(j);
}

static void on_setting_avail_desc(const cJSON *p, void *ctx)
{
    SlotCtx *sc = ctx;
    SettingDesc d;
    parse_setting_desc(p, &d);
    sc->job->avail[sc->idx] = d.present ? 1 : 0;
    desc_free(&d);
    state_step_done(sc->job);
}

static void on_extra_avail(int ok, void *ctx)
{
    SlotCtx *sc = ctx;
    sc->job->avail[sc->idx] = ok ? 1 : 0;
    state_step_done(sc->job);
}

void control_state(Control *ctrl, ControlJsonCb cb, void *ctx)
{
    if (!ctrl || !ctrl->alive) {
        if (cb) cb(NULL, "control closed", ctx);
        return;
    }

    StateJob *j = calloc(1, sizeof *j);
    if (!j) {
        if (cb) cb(NULL, "out of memory", ctx);
        return;
    }
    ctrl_ref(ctrl);
    j->ctrl = ctrl;
    j->cb = cb;
    j->cb_ctx = ctx;
    j->placed = control_layout(ctrl);
    j->nplaced = cJSON_GetArraySize(j->placed);
    j->avail = calloc((size_t)(ctrl->catalog_count > 0 ? ctrl->catalog_count : 1), sizeof *j->avail);
    j->avail_ctxs = calloc((size_t)(ctrl->catalog_count > 0 ? ctrl->catalog_count : 1), sizeof *j->avail_ctxs);

    j->pending = 1 + 7; /* guard + 7 core luna calls */

    cJSON *empty = cJSON_CreateObject();
    call_luna_obj(LUNA_CONN "/getStatus", empty, on_state_net, j);

    const char *snd_keys[2] = { "soundOutput", "eArcSupport" };
    cJSON *snd_p = make_get_settings_params("sound", snd_keys, 2);
    call_luna_obj(LUNA_SETTINGS "/getSystemSettings", snd_p, on_state_sound, j);
    cJSON_Delete(snd_p);

    call_luna_obj(LUNA_TIMER "/getRemainTime", empty, on_state_sleep, j);
    call_luna_obj(LUNA_EIM "/getAllInputStatus", empty, on_state_eim, j);
    call_luna_obj(LUNA_APPMGR_C "/listApps", empty, on_state_apps, j);

    const char *pic_keys[2] = { "pictureMode", "eyeComfortMode" };
    cJSON *pic_p = make_get_settings_params("picture", pic_keys, 2);
    call_luna_obj(LUNA_SETTINGS "/getSystemSettings", pic_p, on_state_pic, j);
    cJSON_Delete(pic_p);

    const char *pm_key[1] = { "pictureMode" };
    cJSON *pm_p = make_get_settings_params("picture", pm_key, 1);
    call_luna_obj(LUNA_SETTINGS "/getSystemSettingDesc", pm_p, on_state_pic_desc, j);
    cJSON_Delete(pm_p);
    cJSON_Delete(empty);

    for (int i = 0; i < ctrl->catalog_count; i++) {
        const CatEntry *e = &ctrl->catalog[i];
        j->avail_ctxs[i].job = j;
        j->avail_ctxs[i].idx = i;
        if (e->source == CAT_BUILTIN) {
            j->avail[i] = 1;
        } else if (e->source == CAT_SETTING) {
            j->pending++;
            const char *k[1] = { e->key };
            cJSON *p = make_get_settings_params(e->category, k, 1);
            call_luna_obj(LUNA_SETTINGS "/getSystemSettingDesc", p, on_setting_avail_desc, &j->avail_ctxs[i]);
            cJSON_Delete(p);
        } else if (e->source == CAT_EXTRA) {
            if (!e->extra_avail) {
                j->avail[i] = 1;
            } else {
                j->pending++;
                e->extra_avail(e->extra_ctx, on_extra_avail, &j->avail_ctxs[i]);
            }
        }
    }

    state_step_done(j);
}

/* ------------------------------------------------------------------ act() */

typedef struct {
    Control *ctrl;
    ControlJsonCb cb;
    void *cb_ctx;
    char *value;
    char *chosen;
    int entry_idx;
    SettingDesc desc;
    /* For input action (2 parallel calls) */
    int pending;
    cJSON *eim;
    cJSON *apps;
} ActJob;

static ActJob *act_job_new(Control *ctrl, const char *value, ControlJsonCb cb, void *ctx)
{
    ActJob *j = calloc(1, sizeof *j);
    if (!j) return NULL;
    ctrl_ref(ctrl);
    j->ctrl = ctrl;
    j->cb = cb;
    j->cb_ctx = ctx;
    j->value = strdup(value ? value : "");
    j->entry_idx = -1;
    return j;
}

static void act_job_free(ActJob *j)
{
    if (!j) return;
    free(j->value);
    free(j->chosen);
    desc_free(&j->desc);
    cJSON_Delete(j->eim);
    cJSON_Delete(j->apps);
    ctrl_unref(j->ctrl);
    free(j);
}

static void act_fail(ActJob *j, const char *err)
{
    ControlJsonCb cb = j->cb;
    void *ctx = j->cb_ctx;
    act_job_free(j);
    if (cb) cb(NULL, err, ctx);
}

static void act_ok(ActJob *j, cJSON *res)
{
    ControlJsonCb cb = j->cb;
    void *ctx = j->cb_ctx;
    act_job_free(j);
    if (cb) cb(res, NULL, ctx);
    else cJSON_Delete(res);
}

static void on_act_passthrough_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_reply_ok(r)) {
        act_fail(j, luna_err_text(r));
        return;
    }
    act_ok(j, cJSON_Duplicate(r, 1));
}

/* sound */
static void on_sound_set_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_reply_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "soundOutput", j->chosen);
    act_ok(j, res);
}

static void on_sound_get_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    const cJSON *s = r ? cJSON_GetObjectItemCaseSensitive(r, "settings") : NULL;
    const char *cur = s ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "soundOutput")) : NULL;
    remember_output(j->ctrl, cur);

    const char *out = NULL;
    if (strcmp(j->value, "next") == 0) {
        int n = 0;
        const char **outs = build_outputs_list(j->ctrl, &n);
        out = next_in_list(outs, n, cur);
        j->chosen = out ? strdup(out) : strdup("");
        free(outs);
    } else {
        j->chosen = strdup(j->value);
    }

    if (!map_lookup(OUTPUT_NAMES, j->chosen)) {
        char err[256];
        snprintf(err, sizeof err, "not a sound output: %s", j->chosen);
        act_fail(j, err);
        return;
    }

    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "sound");
    cJSON *set = cJSON_CreateObject();
    cJSON_AddStringToObject(set, "soundOutput", j->chosen);
    cJSON_AddItemToObject(p, "settings", set);
    call_luna_obj(LUNA_SETTINGS "/setSystemSettings", p, on_sound_set_reply, j);
    cJSON_Delete(p);
}

/* sleepTimer */
static void on_sleep_add_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_reply_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "sleepTimer", j->chosen);
    act_ok(j, res);
}

static void send_sleep_timer(ActJob *j, const char *v)
{
    int valid = 0;
    for (int i = 0; i < NSLEEP; i++) {
        if (strcmp(SLEEP_STEPS[i], v) == 0) { valid = 1; break; }
    }
    if (!valid) {
        act_fail(j, "the sleep timer is off or 10, 20, 30, 60, 90, 120, 180, 240 minutes");
        return;
    }
    j->chosen = strdup(v);
    cJSON *p = cJSON_CreateObject();
    cJSON_AddNumberToObject(p, "sleepTimeMinute", strcmp(v, "off") == 0 ? 0 : atoi(v));
    call_luna_obj(LUNA_TIMER "/add", p, on_sleep_add_reply, j);
    cJSON_Delete(p);
}

static void on_sleep_get_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    double left = parse_sleep_left(r);
    const char *v = next_in_list(SLEEP_STEPS, NSLEEP, sleep_step(left));
    send_sleep_timer(j, v);
}

/* pictureMode */
static void on_pic_set_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_reply_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "pictureMode", j->value);
    act_ok(j, res);
}

static void on_pic_desc_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    SettingDesc d;
    parse_setting_desc(r, &d);
    int found = 0;
    for (int i = 0; i < d.nvalues; i++) {
        if (strcmp(d.values[i], j->value) == 0) { found = 1; break; }
    }
    desc_free(&d);
    if (!found) {
        char err[256];
        snprintf(err, sizeof err, "not a picture mode the TV offers now: %s", j->value);
        act_fail(j, err);
        return;
    }
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "picture");
    cJSON *set = cJSON_CreateObject();
    cJSON_AddStringToObject(set, "pictureMode", j->value);
    cJSON_AddItemToObject(p, "settings", set);
    call_luna_obj(LUNA_SETTINGS "/setSystemSettings", p, on_pic_set_reply, j);
    cJSON_Delete(p);
}

/* eyeComfort */
static void on_eye_set_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_reply_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "eyeComfort", j->chosen);
    act_ok(j, res);
}

static void on_eye_get_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    const cJSON *s = r ? cJSON_GetObjectItemCaseSensitive(r, "settings") : NULL;
    const char *cur = s ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "eyeComfortMode")) : NULL;
    const char *v = strcmp(j->value, "next") == 0
                    ? ((cur && strcmp(cur, "on") == 0) ? "off" : "on")
                    : j->value;
    if (strcmp(v, "on") != 0 && strcmp(v, "off") != 0) {
        act_fail(j, "Eye Comfort is on or off");
        return;
    }
    j->chosen = strdup(v);
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "picture");
    cJSON *set = cJSON_CreateObject();
    cJSON_AddStringToObject(set, "eyeComfortMode", j->chosen);
    cJSON_AddItemToObject(p, "settings", set);
    call_luna_obj(LUNA_SETTINGS "/setSystemSettings", p, on_eye_set_reply, j);
    cJSON_Delete(p);
}

/* input */
static void on_input_parts_done(ActJob *j)
{
    if (--j->pending > 0) return;
    cJSON *list = build_inputs_array(j->eim, j->apps);
    int found = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        const char *aid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "appId"));
        if (aid && strcmp(aid, j->value) == 0) { found = 1; break; }
    }
    cJSON_Delete(list);
    if (!found) {
        char err[256];
        snprintf(err, sizeof err, "not an input: %s", j->value);
        act_fail(j, err);
        return;
    }
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "id", j->value);
    call_luna_obj(LUNA_APPMGR_C "/launch", p, on_act_passthrough_reply, j);
    cJSON_Delete(p);
}

static void on_input_eim(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    j->eim = r ? cJSON_Duplicate(r, 1) : NULL;
    on_input_parts_done(j);
}

static void on_input_apps(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    j->apps = r ? cJSON_Duplicate(r, 1) : NULL;
    on_input_parts_done(j);
}

/* run */
static void on_run_builtin_done(cJSON *res, const char *err, void *ctx)
{
    ActJob *j = ctx;
    cJSON_Delete(res);
    if (err) { act_fail(j, err); return; }
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "run", e->id);
    act_ok(j, out);
}

static void on_run_extra_done(const char *err, void *ctx)
{
    ActJob *j = ctx;
    if (err) { act_fail(j, err); return; }
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "run", e->id);
    act_ok(j, out);
}

static void on_run_extra_avail(int ok, void *ctx)
{
    ActJob *j = ctx;
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    if (!ok) {
        char err[256];
        snprintf(err, sizeof err, "%s isn't available on this TV", e->title);
        act_fail(j, err);
        return;
    }
    e->extra_run(e->extra_ctx, on_run_extra_done, j);
}

static int str_in_null_list(const char *const *list, const char *s)
{
    if (!list || !s) return 0;
    for (int i = 0; list[i]; i++) {
        if (strcmp(list[i], s) == 0) return 1;
    }
    return 0;
}

static void on_run_setting_set_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_reply_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    log_msg("control: %s %s", e->key, j->chosen ? j->chosen : "");
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "run", e->id);
    act_ok(j, out);
}

static void on_run_setting_get_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    const cJSON *s = r ? cJSON_GetObjectItemCaseSensitive(r, "settings") : NULL;
    const cJSON *cur_j = s ? cJSON_GetObjectItemCaseSensitive(s, e->key) : NULL;

    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", e->category);
    cJSON *set = cJSON_CreateObject();

    if (e->steps && e->nsteps > 0) {
        double cur = json_to_num(cur_j);
        int chosen = e->steps[0];
        for (int i = 0; i < e->nsteps; i++) {
            if ((double)e->steps[i] > cur) { chosen = e->steps[i]; break; }
        }
        char buf[32];
        snprintf(buf, sizeof buf, "%d", chosen);
        j->chosen = strdup(buf);
        cJSON_AddNumberToObject(set, e->key, chosen);
    } else {
        const char **vals = malloc((size_t)(j->desc.nvalues > 0 ? j->desc.nvalues : 1) * sizeof *vals);
        int nvals = 0;
        for (int i = 0; i < j->desc.nvalues; i++) {
            if (!str_in_null_list(e->skip, j->desc.values[i])) {
                vals[nvals++] = j->desc.values[i];
            }
        }
        if (nvals == 0) {
            free(vals);
            cJSON_Delete(set);
            cJSON_Delete(p);
            char err[256];
            snprintf(err, sizeof err, "the TV offers no %s now", e->key);
            act_fail(j, err);
            return;
        }
        char cur_str[128];
        json_val_to_str(cur_j, cur_str, sizeof cur_str);
        const char *v = next_in_list(vals, nvals, cur_j ? cur_str : NULL);
        j->chosen = strdup(v);
        free(vals);
        cJSON_AddStringToObject(set, e->key, j->chosen);
    }

    cJSON_AddItemToObject(p, "settings", set);
    call_luna_obj(LUNA_SETTINGS "/setSystemSettings", p, on_run_setting_set_reply, j);
    cJSON_Delete(p);
}

static void on_run_setting_desc2(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    parse_setting_desc(r, &j->desc);
    if (!j->desc.present || !j->desc.usable) {
        char err[256];
        snprintf(err, sizeof err, "%s can't be changed now", e->key);
        act_fail(j, err);
        return;
    }
    const char *k[1] = { e->key };
    cJSON *p = make_get_settings_params(e->category, k, 1);
    call_luna_obj(LUNA_SETTINGS "/getSystemSettings", p, on_run_setting_get_reply, j);
    cJSON_Delete(p);
}

static void on_run_setting_avail(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    SettingDesc d;
    parse_setting_desc(r, &d);
    int present = d.present;
    desc_free(&d);
    if (!present) {
        char err[256];
        snprintf(err, sizeof err, "%s isn't available on this TV", e->title);
        act_fail(j, err);
        return;
    }
    const char *k[1] = { e->key };
    cJSON *p = make_get_settings_params(e->category, k, 1);
    call_luna_obj(LUNA_SETTINGS "/getSystemSettingDesc", p, on_run_setting_desc2, j);
    cJSON_Delete(p);
}

void control_act(Control *ctrl, const char *action, const char *value,
                 const cJSON *body, ControlJsonCb cb, void *ctx)
{
    if (!ctrl || !ctrl->alive) {
        if (cb) cb(NULL, "control closed", ctx);
        return;
    }
    if (!action) action = "";

    if (strcmp(action, "powerOff") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "reason", "remoteKey");
        call_luna_obj(LUNA_POWER "/powerOff", p, on_act_passthrough_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "screenOff") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "standbyMode", "active");
        call_luna_obj(LUNA_POWER "/turnOffScreen", p, on_act_passthrough_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "sound") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        const char *k[1] = { "soundOutput" };
        cJSON *p = make_get_settings_params("sound", k, 1);
        call_luna_obj(LUNA_SETTINGS "/getSystemSettings", p, on_sound_get_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "sleepTimer") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (value && strcmp(value, "next") == 0) {
            cJSON *empty = cJSON_CreateObject();
            call_luna_obj(LUNA_TIMER "/getRemainTime", empty, on_sleep_get_reply, j);
            cJSON_Delete(empty);
        } else {
            send_sleep_timer(j, value ? value : "");
        }
        return;
    }
    if (strcmp(action, "pictureMode") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        const char *k[1] = { "pictureMode" };
        cJSON *p = make_get_settings_params("picture", k, 1);
        call_luna_obj(LUNA_SETTINGS "/getSystemSettingDesc", p, on_pic_desc_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "eyeComfort") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        const char *k[1] = { "eyeComfortMode" };
        cJSON *p = make_get_settings_params("picture", k, 1);
        call_luna_obj(LUNA_SETTINGS "/getSystemSettings", p, on_eye_get_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "input") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        j->pending = 3; /* guard + 2 calls */
        cJSON *empty = cJSON_CreateObject();
        call_luna_obj(LUNA_EIM "/getAllInputStatus", empty, on_input_eim, j);
        call_luna_obj(LUNA_APPMGR_C "/listApps", empty, on_input_apps, j);
        cJSON_Delete(empty);
        on_input_parts_done(j);
        return;
    }
    if (strcmp(action, "run") == 0) {
        const char *cid = value ? value : "";
        int idx = -1;
        const CatEntry *e = find_entry(ctrl, cid, &idx);
        int runnable = e && ((e->source == CAT_BUILTIN && e->builtin_act != NULL)
                             || e->source == CAT_SETTING
                             || (e->source == CAT_EXTRA && e->extra_run != NULL));
        if (!runnable) {
            char err[256];
            snprintf(err, sizeof err, "not a control that steps or switches: %s", cid);
            if (cb) cb(NULL, err, ctx);
            return;
        }
        ActJob *j = act_job_new(ctrl, cid, cb, ctx);
        j->entry_idx = idx;
        if (e->source == CAT_BUILTIN) {
            control_act(ctrl, e->builtin_act, "next", NULL, on_run_builtin_done, j);
        } else if (e->source == CAT_SETTING) {
            const char *k[1] = { e->key };
            cJSON *p = make_get_settings_params(e->category, k, 1);
            call_luna_obj(LUNA_SETTINGS "/getSystemSettingDesc", p, on_run_setting_avail, j);
            cJSON_Delete(p);
        } else {
            if (!e->extra_avail) e->extra_run(e->extra_ctx, on_run_extra_done, j);
            else e->extra_avail(e->extra_ctx, on_run_extra_avail, j);
        }
        return;
    }
    if (strcmp(action, "layout") == 0) {
        const cJSON *controls = body ? cJSON_GetObjectItemCaseSensitive(body, "controls") : NULL;
        cJSON *list = control_clean(ctrl, controls);
        cJSON *cfg = ctrl_read_config(ctrl);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "controlCenter");
        cJSON_AddItemToObject(cfg, "controlCenter", cJSON_Duplicate(list, 1));
        ctrl_write_config(ctrl, cfg);
        cJSON_Delete(cfg);

        cJSON *res = cJSON_CreateObject();
        cJSON_AddItemToObject(res, "controls", list);
        if (cb) cb(res, NULL, ctx);
        else cJSON_Delete(res);
        return;
    }
    if (strcmp(action, "reset") == 0) {
        cJSON *cfg = ctrl_read_config(ctrl);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "controlCenter");
        ctrl_write_config(ctrl, cfg);
        cJSON_Delete(cfg);

        cJSON *res = cJSON_CreateObject();
        cJSON_AddItemToObject(res, "controls", control_layout(ctrl));
        if (cb) cb(res, NULL, ctx);
        else cJSON_Delete(res);
        return;
    }

    char err[256];
    snprintf(err, sizeof err, "unknown action: %s", action);
    if (cb) cb(NULL, err, ctx);
}

void control_act_body(Control *ctrl, const cJSON *body, ControlJsonCb cb, void *ctx)
{
    const char *action = body ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(body, "action")) : "";
    const cJSON *val_j = body ? cJSON_GetObjectItemCaseSensitive(body, "value") : NULL;
    char val_buf[256];
    const char *val = NULL;
    if (val_j && !cJSON_IsNull(val_j)) {
        json_val_to_str(val_j, val_buf, sizeof val_buf);
        val = val_buf;
    }
    control_act(ctrl, action ? action : "", val, body, cb, ctx);
}

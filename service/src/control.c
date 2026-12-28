/* Home+ native service: Control Center quick controls. */
#include "control.h"

#include <ctype.h>
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "js.h"
#include "lang.h"
#include "luna_bus.h"
#include "luna_util.h"
#include "util.h"

#define LUNA_POWER    "luna://com.webos.service.tvpower/power"
#define LUNA_POWER_4  "luna://com.webos.service.tv.power" /* webOS 4.0's, for the screen */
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

typedef struct StateJob StateJob;

struct Control {
    int refcount;
    int alive;
    cJSON *(*read_config)(void *ctx);
    int (*write_config)(const cJSON *cfg, void *ctx);
    int (*live_tv)(void *ctx);
    void *config_ctx;

    StateJob *kept;     /* what the TV said for the last state (control_last), with the changes made since */
    unsigned asked;     /* how many states were asked for: an older one doesn't take a newer one's place */
    unsigned changes;   /* how many changes were made: nor does one asked for before a change */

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

static int ctrl_write_config(const Control *ctrl, const cJSON *cfg)
{
    return ctrl->write_config ? ctrl->write_config(cfg, ctrl->config_ctx) : config_write(cfg);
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

static void state_job_free(StateJob *j);

static void ctrl_unref(Control *ctrl)
{
    if (!ctrl) return;
    if (--ctrl->refcount > 0) return;
    state_job_free(ctrl->kept);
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
    (void)ctrl_write_config(ctrl, cfg); /* (one that can't be kept is still offered while the service runs) */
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

/* Values here are JSON of any type, from the TV or from a page, taken as a page's script takes them:
 * what's true, what number it is, what it prints as, and which is the same one ("1" isn't 1). */

/* NaN for what isn't a number */
static double number_of(const cJSON *v)
{
    if (!v) return NAN;
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsNull(v) || cJSON_IsFalse(v)) return 0;
    if (cJSON_IsTrue(v)) return 1;
    if (!cJSON_IsString(v) || !v->valuestring) return NAN;
    const char *s = v->valuestring;
    while (isspace((unsigned char)*s)) s++;
    if (!*s) return 0;
    const char *t = (*s == '+' || *s == '-') ? s + 1 : s;
    if ((isalpha((unsigned char)*t)) && strncmp(t, "Infinity", 8) != 0) return NAN; /* (strtod takes "nan", "inf") */
    char *end = NULL;
    double d = strtod(s, &end);
    while (end && isspace((unsigned char)*end)) end++;
    return end && !*end ? d : NAN;
}

/* number_of(), 0 where it's no number */
static double number_or_0(const cJSON *v)
{
    double d = number_of(v);
    return isnan(d) ? 0 : d;
}

/* as the page prints it in a message; a missing one is "undefined" */
static void print_value(StrBuf *sb, const cJSON *v)
{
    if (!v) {
        sb_puts(sb, "undefined");
    } else if (cJSON_IsNull(v)) {
        sb_puts(sb, "null");
    } else if (cJSON_IsBool(v)) {
        sb_puts(sb, cJSON_IsTrue(v) ? "true" : "false");
    } else if (cJSON_IsString(v)) {
        sb_puts(sb, v->valuestring ? v->valuestring : "");
    } else if (cJSON_IsNumber(v)) {
        double d = v->valuedouble;
        if (isnan(d)) sb_puts(sb, "NaN");
        else if (isinf(d)) sb_puts(sb, d < 0 ? "-Infinity" : "Infinity");
        else if (floor(d) == d && fabs(d) < 1e21) sb_printf(sb, "%.0f", d);
        else {
            char buf[40];
            for (int p = 1; p <= 17; p++) {
                snprintf(buf, sizeof buf, "%.*g", p, d);
                if (strtod(buf, NULL) == d) break;
            }
            sb_puts(sb, buf);
        }
    } else if (cJSON_IsArray(v)) {
        const cJSON *it = NULL;
        int first = 1;
        cJSON_ArrayForEach(it, v) {
            if (!first) sb_putc(sb, ',');
            first = 0;
            if (!cJSON_IsNull(it)) print_value(sb, it);
        }
    } else {
        sb_puts(sb, "[object Object]");
    }
}

static int same_value(const cJSON *a, const cJSON *b)
{
    if (!a || !b) return 0;
    if (cJSON_IsString(a) && cJSON_IsString(b)) return strcmp(a->valuestring, b->valuestring) == 0;
    if (cJSON_IsNumber(a) && cJSON_IsNumber(b)) return a->valuedouble == b->valuedouble;
    if (cJSON_IsBool(a) && cJSON_IsBool(b)) return cJSON_IsTrue(a) == cJSON_IsTrue(b);
    return cJSON_IsNull(a) && cJSON_IsNull(b);
}

static int is_word(const cJSON *v, const char *word)
{
    return v && cJSON_IsString(v) && v->valuestring && strcmp(v->valuestring, word) == 0;
}

/* ------------------------------------------------------------------ describe / settings helpers */

typedef struct {
    int present;
    int usable;
    cJSON *values; /* what it offers now, as the TV gives them */
} SettingDesc;

static void desc_free(SettingDesc *d)
{
    if (!d) return;
    cJSON_Delete(d->values);
    d->values = NULL;
    d->present = 0;
    d->usable = 0;
}

static void parse_setting_desc(const cJSON *r, SettingDesc *out)
{
    memset(out, 0, sizeof *out);
    out->values = cJSON_CreateArray();
    if (!luna_ok(r)) return;
    const cJSON *results = cJSON_GetObjectItemCaseSensitive(r, "results");
    if (!cJSON_IsArray(results) || cJSON_GetArraySize(results) < 1) return;
    const cJSON *d = cJSON_GetArrayItem(results, 0);
    if (!cJSON_IsObject(d)) return;

    out->present = 1;
    const cJSON *ui = cJSON_GetObjectItemCaseSensitive(d, "ui");
    out->usable = !(cJSON_IsObject(ui) && cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(ui, "active")));

    const cJSON *values = cJSON_GetObjectItemCaseSensitive(d, "values");
    const cJSON *arr = cJSON_IsObject(values) ? cJSON_GetObjectItemCaseSensitive(values, "arrayExt") : NULL;
    if (!cJSON_IsArray(arr)) return;
    const cJSON *m = NULL;
    cJSON_ArrayForEach(m, arr) {
        if (!js_yes(cJSON_GetObjectItemCaseSensitive(m, "visible"))) continue;
        if (!js_yes(cJSON_GetObjectItemCaseSensitive(m, "active"))) continue;
        const cJSON *val = cJSON_GetObjectItemCaseSensitive(m, "value");
        if (val) cJSON_AddItemToArray(out->values, cJSON_Duplicate(val, 1));
    }
}

/* a picture mode as the Control Center lists it: its id and LG's name for it */
static cJSON *picture_mode(const cJSON *id)
{
    StrBuf sb;
    sb_init(&sb);
    print_value(&sb, id);
    const char *raw = sb.data ? sb.data : "";
    const char *mapped = map_lookup(PICTURE_NAMES, raw);
    cJSON *m = cJSON_CreateObject();
    cJSON_AddItemToObject(m, "id", cJSON_Duplicate(id, 1));
    cJSON_AddStringToObject(m, "label", tr(mapped ? mapped : raw));
    sb_free(&sb);
    return m;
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
    if (!luna_ok(r)) return 0.0;
    double mins = number_or_0(cJSON_GetObjectItemCaseSensitive(r, "sleepTimeMinute"));
    double secs = number_or_0(cJSON_GetObjectItemCaseSensitive(r, "sleepTimeSecond"));
    return mins + secs / 60.0;
}

/* The devices behind another on a port (a player behind an AV receiver: CEC depth 2 or more in eim's
 * subList), less those the TV says are off (webOS 9 gives no cecPower, so there they're listed too), as LG's
 * own list of inputs shows them, each an input of its own. Its appId, which control_input_launch() opens, is
 * "<the port's app>#<CEC uniqueId>#<CEC physical address, in hex>". */
static void add_inputs_behind(cJSON *list, const cJSON *port)
{
    const cJSON *sub = cJSON_GetObjectItemCaseSensitive(port, "subList");
    if (!js_yes(cJSON_GetObjectItemCaseSensitive(port, "hdmiPlugIn")) || !cJSON_IsArray(sub)) return;
    const cJSON *s = NULL;
    cJSON_ArrayForEach(s, sub) {
        const cJSON *name = cJSON_GetObjectItemCaseSensitive(s, "osdName");
        const cJSON *uid = cJSON_GetObjectItemCaseSensitive(s, "uniqueId");
        if (!is_word(cJSON_GetObjectItemCaseSensitive(s, "id"), "SIMPLINK")) continue;
        if (!(number_of(cJSON_GetObjectItemCaseSensitive(s, "depth")) >= 2)) continue;
        if (!js_yes(name) || is_word(cJSON_GetObjectItemCaseSensitive(s, "cecPower"), "Off")) continue;
        if (!cJSON_IsNumber(uid) || !isfinite(uid->valuedouble) || uid->valuedouble < 0
            || floor(uid->valuedouble) != uid->valuedouble) continue;

        StrBuf id, label;
        sb_init(&id);
        sb_init(&label);
        print_value(&id, cJSON_GetObjectItemCaseSensitive(port, "appId"));
        sb_putc(&id, '#');
        print_value(&id, uid);
        sb_putc(&id, '#');
        const cJSON *address = cJSON_GetObjectItemCaseSensitive(s, "physicalAddress");
        if (number_of(address) > 0) {
            if (cJSON_IsNumber(address) && address->valuedouble < 1e15)
                sb_printf(&id, "%llx", (unsigned long long)address->valuedouble);
            else
                print_value(&id, address);
        }
        print_value(&label, name);

        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "appId", id.data ? id.data : "");
        cJSON_AddStringToObject(it, "label", label.data ? label.data : "");
        cJSON_AddStringToObject(it, "device", "");
        cJSON_AddTrueToObject(it, "plugged");
        cJSON_AddItemToArray(list, it);
        sb_free(&id);
        sb_free(&label);
    }
}

/* adds a JSON string from part of one */
static void add_part(cJSON *obj, const char *name, const char *s, size_t len)
{
    char *part = strndup(s, len);
    cJSON_AddStringToObject(obj, name, part ? part : "");
    free(part);
}

cJSON *control_input_launch(const char *id)
{
    cJSON *p = cJSON_CreateObject();
    if (!p || !id) return p;
    /* an input behind another: "<app>#<digits>#<hex, or nothing>", opened as LG's own launch point for it
     * does (seen on a G4, webOS 10.3.1), its port's app told which device */
    const char *s = id;
    while (isalnum((unsigned char)*s) || *s == '_' || *s == '.' || *s == '-') s++;
    size_t app_len = (size_t)(s - id);
    if (app_len && *s == '#') {
        const char *num = ++s;
        while (*s >= '0' && *s <= '9') s++;
        size_t num_len = (size_t)(s - num);
        if (num_len && *s == '#') {
            const char *address = ++s;
            while ((*s >= '0' && *s <= '9') || (*s >= 'a' && *s <= 'f')) s++;
            if (!*s) {
                add_part(p, "id", id, app_len);
                cJSON *params = cJSON_AddObjectToObject(p, "params");
                cJSON_AddStringToObject(params, "id", "uniqueId");
                add_part(params, "value", num, num_len);
                if (*address) cJSON_AddStringToObject(params, "PhysicalAddress", address);
                return p;
            }
        }
    }
    cJSON_AddStringToObject(p, "id", id); /* any other app */
    return p;
}

/* If listApps omits the tuner, share one lookup across both views on the service loop.
 * The built-in tuner stays the same for the service lifetime, so webOS's yes or no is kept. A timeout or an error of the
 * bus's also has returnValue false, but it's no answer about the tuner: the next one who wants to know asks again. */
typedef struct LiveCheck {
    ControlBoolCb cb;
    void *ctx;
    struct LiveCheck *next;
} LiveCheck;

static int tuner_present = -1;
static LiveCheck *tuner_waiters;

/* webOS says no by naming the app ("Invalid appId specified OR Unsupported Application Type: <id>"). The other failures
 * name the call or the service at most. */
static int says_no_tuner(const cJSON *reply)
{
    return cJSON_IsFalse(js_get(reply, "returnValue")) && strstr(luna_error(reply, ""), CONTROL_LIVE_TV) != NULL;
}

static void on_live_info(const cJSON *reply, void *ctx)
{
    (void)ctx;
    const cJSON *ok = js_get(reply, "returnValue");
    const char *id = js_str(js_get(reply, "appInfo"), "id");
    if (says_no_tuner(reply)) tuner_present = 0;
    if (cJSON_IsTrue(ok) && !strcmp(id, CONTROL_LIVE_TV)) tuner_present = 1;

    LiveCheck *check = tuner_waiters;
    tuner_waiters = NULL;
    while (check) {
        LiveCheck *next = check->next;
        check->cb(tuner_present == 1, check->ctx);
        free(check);
        check = next;
    }
}

void control_check_live_tv(int listed, ControlBoolCb cb, void *ctx)
{
    if (listed) { cb(1, ctx); return; }
    if (tuner_present >= 0) { cb(tuner_present, ctx); return; }
    LiveCheck *check = malloc(sizeof *check);
    if (!check) { cb(0, ctx); return; }
    *check = (LiveCheck){ cb, ctx, tuner_waiters };
    tuner_waiters = check;
    if (check->next) return;
    if (!luna_call(LUNA_APPMGR_C "/getAppInfo", "{\"id\":\"" CONTROL_LIVE_TV "\"}", 2000, on_live_info, NULL))
        on_live_info(NULL, NULL);
}

/* From listApps's answer: 1 if it has Live TV, 0 if it hasn't, -1 if it lists no apps (webOS isn't up yet, or didn't answer) */
static int has_live_tv(const cJSON *apps_resp)
{
    const cJSON *a = NULL;
    cJSON_ArrayForEach(a, js_get(apps_resp, "apps")) {
        if (strcmp(js_str(a, "id"), CONTROL_LIVE_TV) == 0) return 1;
    }
    return cJSON_GetArraySize(js_get(apps_resp, "apps")) ? 0 : -1;
}

/* With no list there's nothing the tuner is missing from: webOS isn't asked about it, and it isn't shown this time */
static void check_live_tv_in(const cJSON *apps_resp, ControlBoolCb cb, void *ctx)
{
    int listed = has_live_tv(apps_resp);
    if (listed < 0) cb(0, ctx);
    else control_check_live_tv(listed, cb, ctx);
}

cJSON *control_inputs(const cJSON *eim, int live_tv)
{
    cJSON *list = cJSON_CreateArray();
    if (live_tv) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "appId", CONTROL_LIVE_TV);
        cJSON_AddStringToObject(it, "label", tr("Live TV"));
        cJSON_AddStringToObject(it, "device", "");
        cJSON_AddTrueToObject(it, "plugged");
        cJSON_AddItemToArray(list, it);
    }
    const cJSON *devs = eim ? cJSON_GetObjectItemCaseSensitive(eim, "devices") : NULL;
    if (cJSON_IsArray(devs)) {
        const cJSON *d = NULL;
        cJSON_ArrayForEach(d, devs) {
            const cJSON *app_id = cJSON_GetObjectItemCaseSensitive(d, "appId");
            if (!js_yes(app_id)) continue;
            const cJSON *named = cJSON_GetObjectItemCaseSensitive(d, "label");
            const cJSON *label = js_yes(named) ? named : cJSON_GetObjectItemCaseSensitive(d, "id");
            const cJSON *spd = cJSON_GetObjectItemCaseSensitive(d, "spdProductDescription");

            cJSON *it = cJSON_CreateObject();
            cJSON_AddItemToObject(it, "appId", cJSON_Duplicate(app_id, 1));
            if (label) cJSON_AddItemToObject(it, "label", cJSON_Duplicate(label, 1));
            /* what's behind it, unless that's its own name over again */
            if (js_yes(spd) && !same_value(spd, named)) cJSON_AddItemToObject(it, "device", cJSON_Duplicate(spd, 1));
            else cJSON_AddStringToObject(it, "device", "");
            cJSON_AddBoolToObject(it, "plugged", js_yes(cJSON_GetObjectItemCaseSensitive(d, "hdmiPlugIn")));
            cJSON_AddItemToArray(list, it);
            add_inputs_behind(list, d);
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
        ctrl->live_tv = opts->live_tv;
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

    /* Built-in catalogue, in the order the state lists it. */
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

/* ------------------------------------------------------------------ state()
 * Everything is asked at once and the answers are kept (Control.kept), so that a panel can open with the last state
 * and have the new one a moment later, and a change shows as soon as the TV has taken it. */

typedef struct {
    int available;
    int on; /* -1 null, 0 false, 1 true */
    char *value;
    char *title;
    char *icon;
} PlacedReading;

typedef struct {
    StateJob *job;
    int idx;
} SlotCtx;

struct StateJob {
    Control *ctrl; /* (NULL once it's kept: the control has it, not the other way round) */
    ControlJsonCb cb;
    void *cb_ctx;
    int pending;
    unsigned turn, changes; /* ctrl->asked and ctrl->changes as it was asked for */
    char lang[16];          /* the language its words are in */

    cJSON *placed; /* cleaned layout array */
    int nplaced;

    /* Core replies */
    cJSON *net;
    cJSON *sound;
    cJSON *sleep_r;
    int64_t sleep_at; /* when it came: the timer has run on since */
    cJSON *eim;
    int live_tv;      /* whether webOS has Live TV */
    cJSON *pic;
    SettingDesc pic_desc;

    /* Per-catalog availability */
    int *avail;
    int *placed_at; /* where the control is among those placed, or -1 */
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
    cJSON_Delete(j->pic);
    desc_free(&j->pic_desc);
    free(j->avail);
    free(j->placed_at);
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

/* The sleep timer's minutes left, now */
static double sleep_left(const StateJob *j)
{
    double left = parse_sleep_left(j->sleep_r);
    if (left > 0.0) left -= (double)(monotonic_ms() - j->sleep_at) / 60000.0;
    return left > 0.0 ? left : 0.0;
}

/* The state, as the panels take it, of what the TV said */
static cJSON *state_json(Control *ctrl, StateJob *j)
{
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

    /* webOS 4 has no sleep timer of LG's to set */
    int timer_at = -1;
    if (luna_no_service(j->sleep_r) && find_entry(ctrl, "sleepTimer", &timer_at)) j->avail[timer_at] = 0;
    double left = sleep_left(j);
    char sleep_str[32];
    int sleep_ceil = 0;
    if (left > 0.0) {
        sleep_ceil = js_to_int(ceil(left));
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
    const cJSON *mode = NULL;
    cJSON_ArrayForEach(mode, j->pic_desc.values) cJSON_AddItemToArray(modes_j, picture_mode(mode));
    cJSON_AddItemToObject(pic_j, "modes", modes_j);
    cJSON_AddItemToObject(st, "picture", pic_j);

    /* eyeComfort */
    cJSON_AddStringToObject(st, "eyeComfort", eye ? eye : "");

    /* inputs */
    cJSON_AddItemToObject(st, "inputs", control_inputs(j->eim, j->live_tv));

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
    return st;
}

static void drop_kept(Control *ctrl)
{
    state_job_free(ctrl->kept);
    ctrl->kept = NULL;
}

/* Keeps what a state was made of, unless a later one is kept, something was changed since it was asked for, or the
 * TV didn't answer (its services aren't up yet, say): what couldn't be read then isn't shown as the last known. */
static void keep_or_free(Control *ctrl, StateJob *j)
{
    int newer = !ctrl->kept || (int)(j->turn - ctrl->kept->turn) > 0;
    if (!newer || j->changes != ctrl->changes || !luna_ok(j->net) || !luna_ok(j->sound) || !luna_ok(j->pic) || !luna_ok(j->eim)) {
        state_job_free(j);
        return;
    }
    drop_kept(ctrl);
    ctrl->kept = j;
    j->ctrl = NULL;
    j->cb = NULL;
    ctrl_unref(ctrl);
}

static void state_finish(StateJob *j)
{
    Control *ctrl = j->ctrl;
    ControlJsonCb cb = j->cb;
    void *cb_ctx = j->cb_ctx;
    if (!ctrl->alive) {
        state_job_free(j);
        if (cb) cb(NULL, "control closed", cb_ctx);
        return;
    }
    cJSON *st = state_json(ctrl, j);
    keep_or_free(ctrl, j);
    if (cb) cb(st, NULL, cb_ctx);
    else cJSON_Delete(st);
}

cJSON *control_last(Control *ctrl)
{
    if (!ctrl || !ctrl->alive || !ctrl->kept || strcmp(ctrl->kept->lang, lang_tag()) != 0) return NULL;
    return state_json(ctrl, ctrl->kept);
}

static void state_step_done(StateJob *j);

/* What a placed setting shows, from its description and value */
static void read_setting(Control *ctrl, StateJob *j, int pidx)
{
    const cJSON *pc = cJSON_GetArrayItem(j->placed, pidx);
    const char *cid = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pc, "id"));
    const CatEntry *e = find_entry(ctrl, cid, NULL);
    PlacedReading *rd = &j->readings[pidx];
    const SettingDesc *d = &j->read_descs[pidx];
    const cJSON *s = j->read_vals[pidx] ? cJSON_GetObjectItemCaseSensitive(j->read_vals[pidx], "settings") : NULL;
    const cJSON *v = (e && s) ? cJSON_GetObjectItemCaseSensitive(s, e->key) : NULL;

    free(rd->value);
    rd->value = NULL;
    if (!e || !d->present || !v) {
        rd->available = 0;
        rd->on = -1;
    } else {
        StrBuf raw;
        sb_init(&raw);
        print_value(&raw, v);
        const char *text = raw.data ? raw.data : "";
        const char *mapped = map_lookup(e->names, text);
        rd->available = d->usable;
        rd->value = strdup(tr(mapped ? mapped : text));
        rd->on = e->off_val ? !is_word(v, e->off_val) : -1;
        sb_free(&raw);
    }
}

static void on_setting_read_finish(StateJob *j, int pidx)
{
    if (--j->read_parts[pidx] > 0) return;
    read_setting(j->ctrl, j, pidx);
    state_step_done(j);
}

static void on_setting_read_val(const cJSON *payload, void *ctx)
{
    SlotCtx *sc = ctx;
    sc->job->read_vals[sc->idx] = payload ? cJSON_Duplicate(payload, 1) : NULL;
    on_setting_read_finish(sc->job, sc->idx);
}

static void set_reading(PlacedReading *rd, int available, int on, const char *value, const char *title)
{
    free(rd->value);
    free(rd->title);
    rd->available = available ? 1 : 0;
    rd->on = on;
    rd->value = value ? strdup(value) : NULL;
    rd->title = title ? strdup(title) : NULL;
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
        set_reading(rd, available, on, value, title_override);
    }
    state_step_done(sc->job);
}

static void state_step_done(StateJob *j)
{
    if (--j->pending == 0) state_finish(j);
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
    j->sleep_at = monotonic_ms();
    state_step_done(j);
}

static void on_state_eim(const cJSON *p, void *ctx)
{
    StateJob *j = ctx;
    j->eim = p ? cJSON_Duplicate(p, 1) : NULL;
    state_step_done(j);
}

static void on_state_live(int live_tv, void *ctx)
{
    StateJob *j = ctx;
    j->live_tv = live_tv;
    state_step_done(j);
}

static void on_state_apps(const cJSON *p, void *ctx)
{
    check_live_tv_in(p, on_state_live, ctx);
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
    StateJob *j = sc->job;
    int at = j->placed_at[sc->idx];
    SettingDesc d;
    parse_setting_desc(p, &d);
    j->avail[sc->idx] = d.present ? 1 : 0;
    if (at >= 0) { /* (its value's answer needs it too) */
        j->read_descs[at] = d;
        on_setting_read_finish(j, at);
    } else {
        desc_free(&d);
        state_step_done(j);
    }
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
    j->turn = ++ctrl->asked;
    j->changes = ctrl->changes;
    snprintf(j->lang, sizeof j->lang, "%s", lang_tag());
    j->placed = control_layout(ctrl);
    j->nplaced = cJSON_GetArraySize(j->placed);
    size_t all = (size_t)(ctrl->catalog_count > 0 ? ctrl->catalog_count : 1), on_show = (size_t)(j->nplaced > 0 ? j->nplaced : 1);
    j->avail = calloc(all, sizeof *j->avail);
    j->avail_ctxs = calloc(all, sizeof *j->avail_ctxs);
    j->placed_at = malloc(all * sizeof *j->placed_at);
    for (size_t i = 0; i < all; i++) j->placed_at[i] = -1;
    j->readings = calloc(on_show, sizeof *j->readings);
    j->read_descs = calloc(on_show, sizeof *j->read_descs);
    j->read_vals = calloc(on_show, sizeof *j->read_vals);
    j->read_parts = calloc(on_show, sizeof *j->read_parts);
    j->read_ctxs = calloc(on_show, sizeof *j->read_ctxs);
    for (int i = 0; i < j->nplaced; i++) {
        int at = -1;
        j->readings[i].available = 1;
        j->readings[i].on = -1;
        j->read_ctxs[i] = (SlotCtx){ j, i };
        if (find_entry(ctrl, js_str(cJSON_GetArrayItem(j->placed, i), "id"), &at)) j->placed_at[at] = i;
    }

    int listed = ctrl->live_tv ? ctrl->live_tv(ctrl->config_ctx) : -1;
    j->pending = 1 + 7; /* a guard, the calls every state makes, and whether there's Live TV */

    cJSON *empty = cJSON_CreateObject();
    luna_ask(LUNA_CONN "/getStatus", empty, on_state_net, j);

    const char *snd_keys[2] = { "soundOutput", "eArcSupport" };
    cJSON *snd_p = make_get_settings_params("sound", snd_keys, 2);
    luna_ask(LUNA_SETTINGS "/getSystemSettings", snd_p, on_state_sound, j);
    cJSON_Delete(snd_p);

    luna_ask(LUNA_TIMER "/getRemainTime", empty, on_state_sleep, j);
    luna_ask(LUNA_EIM "/getAllInputStatus", empty, on_state_eim, j);
    if (listed < 0) luna_ask(LUNA_APPMGR_C "/listApps", empty, on_state_apps, j);
    else control_check_live_tv(listed, on_state_live, j);

    const char *pic_keys[2] = { "pictureMode", "eyeComfortMode" };
    cJSON *pic_p = make_get_settings_params("picture", pic_keys, 2);
    luna_ask(LUNA_SETTINGS "/getSystemSettings", pic_p, on_state_pic, j);
    cJSON_Delete(pic_p);

    const char *pm_key[1] = { "pictureMode" };
    cJSON *pm_p = make_get_settings_params("picture", pm_key, 1);
    luna_ask(LUNA_SETTINGS "/getSystemSettingDesc", pm_p, on_state_pic_desc, j);
    cJSON_Delete(pm_p);
    cJSON_Delete(empty);

    for (int i = 0; i < ctrl->catalog_count; i++) {
        const CatEntry *e = &ctrl->catalog[i];
        int at = j->placed_at[i];
        j->avail_ctxs[i] = (SlotCtx){ j, i };
        if (e->source == CAT_BUILTIN) {
            j->avail[i] = 1;
        } else if (e->source == CAT_SETTING) { /* its description; of one on show, its value too */
            j->pending++;
            const char *k[1] = { e->key };
            cJSON *p = make_get_settings_params(e->category, k, 1);
            if (at >= 0) j->read_parts[at] = 2;
            luna_ask(LUNA_SETTINGS "/getSystemSettingDesc", p, on_setting_avail_desc, &j->avail_ctxs[i]);
            if (at >= 0) luna_ask(LUNA_SETTINGS "/getSystemSettings", p, on_setting_read_val, &j->read_ctxs[at]);
            cJSON_Delete(p);
        } else if (e->source == CAT_EXTRA) {
            if (at >= 0 && e->extra_read) {
                j->pending++;
                e->extra_read(e->extra_ctx, on_extra_read, &j->read_ctxs[at]);
            }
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

/* The TV has taken a change: the state kept has it too, and one asked for before it won't be kept. */
static void kept_setting(Control *ctrl, int picture, const char *key, const cJSON *v)
{
    ctrl->changes++;
    if (!ctrl->kept) return;
    cJSON *s = cJSON_GetObjectItemCaseSensitive(picture ? ctrl->kept->pic : ctrl->kept->sound, "settings");
    if (cJSON_IsObject(s)) js_set(s, key, cJSON_Duplicate(v, 1));
    else drop_kept(ctrl);
}

static void kept_word(Control *ctrl, int picture, const char *key, const char *word)
{
    cJSON *v = cJSON_CreateString(word);
    kept_setting(ctrl, picture, key, v);
    cJSON_Delete(v);
}

static void kept_sleep(Control *ctrl, int minutes)
{
    ctrl->changes++;
    StateJob *k = ctrl->kept;
    if (!k) return;
    cJSON_Delete(k->sleep_r);
    k->sleep_r = cJSON_CreateObject();
    cJSON_AddTrueToObject(k->sleep_r, "returnValue");
    cJSON_AddNumberToObject(k->sleep_r, "sleepTimeMinute", minutes);
    k->sleep_at = monotonic_ms();
}

/* A setting of the catalogue, by its place there */
static void kept_control(Control *ctrl, int entry, const cJSON *v)
{
    ctrl->changes++;
    StateJob *k = ctrl->kept;
    int at = k ? k->placed_at[entry] : -1;
    if (at < 0) return;
    cJSON *s = cJSON_GetObjectItemCaseSensitive(k->read_vals[at], "settings");
    if (!cJSON_IsObject(s)) {
        drop_kept(ctrl);
        return;
    }
    js_set(s, ctrl->catalog[entry].key, cJSON_Duplicate(v, 1));
    read_setting(ctrl, k, at);
}

typedef struct {
    Control *ctrl;
    ControlJsonCb cb;
    void *cb_ctx;
    cJSON *value; /* what was asked, as it came (NULL: nothing) */
    char *chosen;
    int entry_idx;
    SettingDesc desc;
    int quick; /* the caller shows the state kept: an extra control's is read again for it */
    int pending; /* of the calls made at once */
    cJSON *cur;  /* a setting's value, as the TV gave it */
    cJSON *next; /* and what it's set to */
    int live_tv;
    cJSON *eim;
    char *refused; /* what tvpower said to Screen Off */
} ActJob;

static ActJob *act_job_new(Control *ctrl, const cJSON *value, ControlJsonCb cb, void *ctx)
{
    ActJob *j = calloc(1, sizeof *j);
    if (!j) {
        if (cb) cb(NULL, "out of memory", ctx);
        return NULL;
    }
    ctrl_ref(ctrl);
    j->ctrl = ctrl;
    j->cb = cb;
    j->cb_ctx = ctx;
    j->value = value ? cJSON_Duplicate(value, 1) : NULL;
    j->entry_idx = -1;
    return j;
}

/* The controls on show, now that cfg (taken) has them */
static void act_saved(Control *ctrl, cJSON *cfg, ControlJsonCb cb, void *ctx)
{
    int rc = ctrl_write_config(ctrl, cfg);
    cJSON_Delete(cfg);
    ctrl->changes++;
    drop_kept(ctrl); /* (it says nothing of a control that wasn't on show) */
    if (!cb) return;
    if (rc != 0) {
        cb(NULL, CONFIG_NOT_WRITTEN, ctx);
        return;
    }
    cJSON *res = cJSON_CreateObject();
    cJSON_AddItemToObject(res, "controls", control_layout(ctrl));
    cb(res, NULL, ctx);
}

static void act(Control *ctrl, const char *action, const cJSON *value,
                const cJSON *body, ControlJsonCb cb, void *ctx);

static void act_job_free(ActJob *j)
{
    if (!j) return;
    cJSON_Delete(j->value);
    free(j->chosen);
    free(j->refused);
    desc_free(&j->desc);
    cJSON_Delete(j->cur);
    cJSON_Delete(j->next);
    cJSON_Delete(j->eim);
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

/* a refusal that says what was asked: "<what>: <value>" */
static void act_refuse(ActJob *j, const char *what)
{
    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "%s: ", what);
    print_value(&sb, j->value);
    char *err = sb_take(&sb);
    act_fail(j, err ? err : what);
    free(err);
}

/* what "value || ''" is as a string: the value itself, or "" */
static char *value_or_empty(const cJSON *v)
{
    StrBuf sb;
    sb_init(&sb);
    if (js_yes(v)) print_value(&sb, v);
    char *s = sb_take(&sb);
    return s ? s : strdup("");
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
    if (!luna_ok(r)) {
        act_fail(j, luna_err_text(r));
        return;
    }
    act_ok(j, cJSON_Duplicate(r, 1));
}

/* Screen Off. webOS 4.0's tvpower can't: an older service does it, and says POWER_ERROR_0005 all the same (so
 * aiowebostv, Home Assistant's library, found). Where that one can't either, tvpower's own word is what went wrong. */
static void on_screen_off_4(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (luna_ok(r) || !strcmp(js_str(r, "errorCode"), "POWER_ERROR_0005")) {
        cJSON *res = cJSON_CreateObject();
        cJSON_AddTrueToObject(res, "returnValue");
        act_ok(j, res);
        return;
    }
    char *why = strdup(luna_no_method(r) && j->refused ? j->refused : luna_err_text(r)); /* (act_fail() frees j first) */
    act_fail(j, why ? why : "out of memory");
    free(why);
}

static cJSON *screen_off_params(void)
{
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "standbyMode", "active");
    return p;
}

static void on_screen_off(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (luna_ok(r)) {
        on_act_passthrough_reply(r, j);
        return;
    }
    j->refused = strdup(luna_err_text(r));
    cJSON *p = screen_off_params();
    luna_ask(LUNA_POWER_4 "/turnOffScreen", p, on_screen_off_4, j);
    cJSON_Delete(p);
}

/* sound */
static void on_sound_set_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    kept_word(j->ctrl, 0, "soundOutput", j->chosen);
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

    if (is_word(j->value, "next")) {
        int n = 0;
        const char **outs = build_outputs_list(j->ctrl, &n);
        const char *out = next_in_list(outs, n, cur);
        j->chosen = out ? strdup(out) : strdup("");
        free(outs);
    } else {
        j->chosen = value_or_empty(j->value);
    }

    if (!map_lookup(OUTPUT_NAMES, j->chosen)) {
        StrBuf sb;
        sb_init(&sb);
        sb_printf(&sb, "not a sound output: %s", j->chosen);
        char *err = sb_take(&sb);
        act_fail(j, err ? err : "not a sound output");
        free(err);
        return;
    }

    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "sound");
    cJSON *set = cJSON_CreateObject();
    cJSON_AddStringToObject(set, "soundOutput", j->chosen);
    cJSON_AddItemToObject(p, "settings", set);
    luna_ask(LUNA_SETTINGS "/setSystemSettings", p, on_sound_set_reply, j);
    cJSON_Delete(p);
}

/* sleepTimer */
static void on_sleep_add_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    kept_sleep(j->ctrl, atoi(j->chosen)); /* ("off": 0) */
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
    luna_ask(LUNA_TIMER "/add", p, on_sleep_add_reply, j);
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
    if (!luna_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    kept_setting(j->ctrl, 1, "pictureMode", j->value);
    cJSON *res = cJSON_CreateObject();
    cJSON_AddItemToObject(res, "pictureMode", cJSON_Duplicate(j->value, 1));
    act_ok(j, res);
}

static void on_pic_desc_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    SettingDesc d;
    parse_setting_desc(r, &d);
    int found = 0;
    const cJSON *m = NULL;
    cJSON_ArrayForEach(m, d.values) {
        if (same_value(m, j->value)) { found = 1; break; }
    }
    desc_free(&d);
    if (!found) {
        act_refuse(j, "not a picture mode the TV offers now");
        return;
    }
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "picture");
    cJSON *set = cJSON_CreateObject();
    cJSON_AddItemToObject(set, "pictureMode", cJSON_Duplicate(j->value, 1));
    cJSON_AddItemToObject(p, "settings", set);
    luna_ask(LUNA_SETTINGS "/setSystemSettings", p, on_pic_set_reply, j);
    cJSON_Delete(p);
}

/* eyeComfort */
static void on_eye_set_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    if (!luna_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    kept_word(j->ctrl, 1, "eyeComfortMode", j->chosen);
    cJSON *res = cJSON_CreateObject();
    cJSON_AddStringToObject(res, "eyeComfort", j->chosen);
    act_ok(j, res);
}

static void on_eye_get_reply(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    const cJSON *s = r ? cJSON_GetObjectItemCaseSensitive(r, "settings") : NULL;
    const char *cur = s ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s, "eyeComfortMode")) : NULL;
    j->chosen = is_word(j->value, "next") ? strdup(cur && strcmp(cur, "on") == 0 ? "off" : "on")
                                          : value_or_empty(j->value);
    if (!j->chosen || (strcmp(j->chosen, "on") != 0 && strcmp(j->chosen, "off") != 0)) {
        act_fail(j, "Eye Comfort is on or off");
        return;
    }
    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", "picture");
    cJSON *set = cJSON_CreateObject();
    cJSON_AddStringToObject(set, "eyeComfortMode", j->chosen);
    cJSON_AddItemToObject(p, "settings", set);
    luna_ask(LUNA_SETTINGS "/setSystemSettings", p, on_eye_set_reply, j);
    cJSON_Delete(p);
}

/* input */
static void on_input_parts_done(ActJob *j)
{
    if (--j->pending > 0) return;
    cJSON *list = control_inputs(j->eim, j->live_tv);
    int found = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, list) {
        if (same_value(cJSON_GetObjectItemCaseSensitive(it, "appId"), j->value)) { found = 1; break; }
    }
    cJSON_Delete(list);
    if (!found) {
        act_refuse(j, "not an input");
        return;
    }
    cJSON *p = cJSON_IsString(j->value) ? control_input_launch(j->value->valuestring) : NULL;
    if (!p) {
        p = cJSON_CreateObject();
        cJSON_AddItemToObject(p, "id", cJSON_Duplicate(j->value, 1));
    }
    luna_ask(LUNA_APPMGR_C "/launch", p, on_act_passthrough_reply, j);
    cJSON_Delete(p);
}

static void on_input_eim(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    j->eim = r ? cJSON_Duplicate(r, 1) : NULL;
    on_input_parts_done(j);
}

static void on_input_live(int live_tv, void *ctx)
{
    ActJob *j = ctx;
    j->live_tv = live_tv;
    on_input_parts_done(j);
}

static void on_input_apps(const cJSON *r, void *ctx)
{
    check_live_tv_in(r, on_input_live, ctx);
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

static void act_ran(ActJob *j)
{
    cJSON *out = cJSON_CreateObject();
    cJSON_AddStringToObject(out, "run", j->ctrl->catalog[j->entry_idx].id);
    act_ok(j, out);
}

static void on_ran_extra_read(int available, int on, const char *value, const char *title, const char *err, void *ctx)
{
    ActJob *j = ctx;
    StateJob *k = j->ctrl->kept;
    int at = k ? k->placed_at[j->entry_idx] : -1;
    if (err) drop_kept(j->ctrl);
    else if (at >= 0) set_reading(&k->readings[at], available, on, value, title);
    act_ran(j);
}

static void on_run_extra_done(const char *err, void *ctx)
{
    ActJob *j = ctx;
    if (err) { act_fail(j, err); return; }
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    j->ctrl->changes++;
    if (j->quick && j->ctrl->kept && e->extra_read) {
        e->extra_read(e->extra_ctx, on_ran_extra_read, j);
        return;
    }
    drop_kept(j->ctrl);
    act_ran(j);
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
    if (!luna_ok(r)) { act_fail(j, luna_err_text(r)); return; }
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    log_msg("control: %s %s", e->key, j->chosen ? j->chosen : "");
    kept_control(j->ctrl, j->entry_idx, j->next);
    act_ran(j);
}

/* The next value, now that both answers are in: what the setting can be, and what it is */
static void on_run_setting_known(ActJob *j)
{
    if (--j->pending > 0) return;
    const CatEntry *e = &j->ctrl->catalog[j->entry_idx];
    if (!j->desc.present || !j->desc.usable) {
        char err[256];
        if (!j->desc.present) snprintf(err, sizeof err, "%s isn't available on this TV", e->title);
        else snprintf(err, sizeof err, "%s can't be changed now", e->key);
        act_fail(j, err);
        return;
    }
    const cJSON *s = j->cur ? cJSON_GetObjectItemCaseSensitive(j->cur, "settings") : NULL;
    const cJSON *cur = s ? cJSON_GetObjectItemCaseSensitive(s, e->key) : NULL;

    cJSON *next = NULL;
    if (e->steps && e->nsteps > 0) {
        double at = number_of(cur);
        int chosen = e->steps[0]; /* a value in between goes up to the next level */
        for (int i = 0; i < e->nsteps; i++) {
            if ((double)e->steps[i] > at) { chosen = e->steps[i]; break; }
        }
        next = cJSON_CreateNumber(chosen);
    } else {
        int n = 0, at = -1;
        const cJSON *v = NULL, *first = NULL, *after = NULL;
        cJSON_ArrayForEach(v, j->desc.values) {
            if (cJSON_IsString(v) && str_in_null_list(e->skip, v->valuestring)) continue;
            if (!first) first = v;
            if (at >= 0 && n == at + 1 && !after) after = v;
            if (at < 0 && same_value(v, cur)) at = n;
            n++;
        }
        if (!n) {
            StrBuf sb;
            sb_init(&sb);
            sb_printf(&sb, "the TV offers no %s now", e->key);
            char *err = sb_take(&sb);
            act_fail(j, err ? err : "the TV offers none now");
            free(err);
            return;
        }
        next = cJSON_Duplicate(after ? after : first, 1);
    }
    j->chosen = cJSON_IsString(next) ? strdup(next->valuestring) : cJSON_PrintUnformatted(next);
    j->next = cJSON_Duplicate(next, 1);

    cJSON *p = cJSON_CreateObject();
    cJSON_AddStringToObject(p, "category", e->category);
    cJSON *set = cJSON_CreateObject();
    cJSON_AddItemToObject(set, e->key, next);
    cJSON_AddItemToObject(p, "settings", set);
    luna_ask(LUNA_SETTINGS "/setSystemSettings", p, on_run_setting_set_reply, j);
    cJSON_Delete(p);
}

static void on_run_setting_desc(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    parse_setting_desc(r, &j->desc);
    on_run_setting_known(j);
}

static void on_run_setting_value(const cJSON *r, void *ctx)
{
    ActJob *j = ctx;
    j->cur = r ? cJSON_Duplicate(r, 1) : NULL;
    on_run_setting_known(j);
}

static void act(Control *ctrl, const char *action, const cJSON *value,
                const cJSON *body, ControlJsonCb cb, void *ctx)
{
    if (!ctrl || !ctrl->alive) {
        if (cb) cb(NULL, "control closed", ctx);
        return;
    }
    if (!action) action = "";

    if (strcmp(action, "powerOff") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "reason", "remoteKey");
        luna_ask(LUNA_POWER "/powerOff", p, on_act_passthrough_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "screenOff") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        cJSON *p = screen_off_params();
        luna_ask(LUNA_POWER "/turnOffScreen", p, on_screen_off, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "sound") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        const char *k[1] = { "soundOutput" };
        cJSON *p = make_get_settings_params("sound", k, 1);
        luna_ask(LUNA_SETTINGS "/getSystemSettings", p, on_sound_get_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "sleepTimer") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        if (is_word(value, "next")) {
            cJSON *empty = cJSON_CreateObject();
            luna_ask(LUNA_TIMER "/getRemainTime", empty, on_sleep_get_reply, j);
            cJSON_Delete(empty);
        } else {
            char *v = value_or_empty(value);
            send_sleep_timer(j, v ? v : "");
            free(v);
        }
        return;
    }
    if (strcmp(action, "pictureMode") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        const char *k[1] = { "pictureMode" };
        cJSON *p = make_get_settings_params("picture", k, 1);
        luna_ask(LUNA_SETTINGS "/getSystemSettingDesc", p, on_pic_desc_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "eyeComfort") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        const char *k[1] = { "eyeComfortMode" };
        cJSON *p = make_get_settings_params("picture", k, 1);
        luna_ask(LUNA_SETTINGS "/getSystemSettings", p, on_eye_get_reply, j);
        cJSON_Delete(p);
        return;
    }
    if (strcmp(action, "input") == 0) {
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        int listed = ctrl->live_tv ? ctrl->live_tv(ctrl->config_ctx) : -1;
        j->pending = 3; /* a guard, the inputs, and whether there's Live TV */
        cJSON *empty = cJSON_CreateObject();
        luna_ask(LUNA_EIM "/getAllInputStatus", empty, on_input_eim, j);
        if (listed < 0) luna_ask(LUNA_APPMGR_C "/listApps", empty, on_input_apps, j);
        else control_check_live_tv(listed, on_input_live, j);
        cJSON_Delete(empty);
        on_input_parts_done(j);
        return;
    }
    if (strcmp(action, "run") == 0) {
        char *cid = value_or_empty(value);
        int idx = -1;
        const CatEntry *e = find_entry(ctrl, cid, &idx);
        free(cid);
        int runnable = e && ((e->source == CAT_BUILTIN && e->builtin_act != NULL)
                             || e->source == CAT_SETTING
                             || (e->source == CAT_EXTRA && e->extra_run != NULL));
        ActJob *j = act_job_new(ctrl, value, cb, ctx);
        if (!j) return;
        if (!runnable) {
            act_refuse(j, "not a control that steps or switches");
            return;
        }
        j->entry_idx = idx;
        j->quick = cJSON_IsTrue(js_get(body, "quick"));
        if (e->source == CAT_BUILTIN) {
            control_act(ctrl, e->builtin_act, "next", NULL, on_run_builtin_done, j);
        } else if (e->source == CAT_SETTING) {
            const char *k[1] = { e->key };
            cJSON *p = make_get_settings_params(e->category, k, 1);
            j->pending = 2;
            luna_ask(LUNA_SETTINGS "/getSystemSettingDesc", p, on_run_setting_desc, j);
            luna_ask(LUNA_SETTINGS "/getSystemSettings", p, on_run_setting_value, j);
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
        cJSON_AddItemToObject(cfg, "controlCenter", list);
        act_saved(ctrl, cfg, cb, ctx);
        return;
    }
    if (strcmp(action, "reset") == 0) {
        cJSON *cfg = ctrl_read_config(ctrl);
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "controlCenter");
        act_saved(ctrl, cfg, cb, ctx);
        return;
    }

    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb, "unknown action: %s", action);
    char *err = sb_take(&sb);
    if (cb) cb(NULL, err ? err : "unknown action", ctx);
    free(err);
}

void control_act(Control *ctrl, const char *action, const char *value,
                 const cJSON *body, ControlJsonCb cb, void *ctx)
{
    cJSON *v = value ? cJSON_CreateString(value) : NULL;
    act(ctrl, action, v, body, cb, ctx);
    cJSON_Delete(v);
}

void control_act_body(Control *ctrl, const cJSON *body, ControlJsonCb cb, void *ctx)
{
    /* the action is "action || ''", the value as it came: its type matters */
    char *action = value_or_empty(body ? cJSON_GetObjectItemCaseSensitive(body, "action") : NULL);
    act(ctrl, action, body ? cJSON_GetObjectItemCaseSensitive(body, "value") : NULL, body, cb, ctx);
    free(action);
}

/* Unit tests for service/src/control.c: its state, controls, layout and inputs, and values of other types. */
#include "control.h"
#include "lang.h"
#include "loop.h"
#include "luna_bus.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

static int failures;

#define CHECK(cond, ...)                                    \
    do {                                                    \
        if (!(cond)) {                                      \
            failures++;                                     \
            printf("  FAIL (line %d): ", __LINE__);         \
            printf(__VA_ARGS__);                            \
            printf("\n");                                   \
        }                                                   \
    } while (0)

#define CHECK_STR(got, want, ...)                                                 \
    do {                                                                          \
        const char *_g = (got);                                                   \
        const char *_w = (want);                                                  \
        if (!_g || !_w || strcmp(_g, _w) != 0) {                                  \
            failures++;                                                           \
            printf("  FAIL (line %d): got \"%s\", want \"%s\" — ", __LINE__,      \
                   _g ? _g : "(null)", _w ? _w : "(null)");                       \
            printf(__VA_ARGS__);                                                  \
            printf("\n");                                                         \
        }                                                                         \
    } while (0)

/* ------------------------------------------------------------------ fake TV harness */

typedef struct {
    char *uri;
    cJSON *params;
} CallLog;

typedef struct {
    int arc;
    int livetv;
    const char *wifi;
    int wired;
    char soundOutput[64];
    char eArcSupport[16];
    int sleepMinutes;
    char pictureMode[64];
    char eyeComfortMode[16];
    char soundMode[64];
    int backlight;
    char energySaving[32];
    char gameOptimization[16];
    char hdrDynamicToneMapping[32];
    const char *const *has; /* NULL => all DESC keys */
    int sdr;
    /* replies of this test's own: for a call whose URI ends so (and, for settings, asks for that key) */
    struct { const char *suffix, *key, *json; } own[8];
    int nown;
    /* the next answer to a call whose URI ends so is held back until let_go() */
    const char *hold;
    LunaCallCb held_cb;
    void *held_ctx;
    cJSON *held;

    CallLog *calls;
    int ncalls;
    int cap_calls;
} FakeTv;

typedef struct {
    cJSON *cfg;
} MemCfg;

static cJSON *mem_read(void *ctx)
{
    MemCfg *m = ctx;
    return m->cfg ? cJSON_Duplicate(m->cfg, 1) : cJSON_CreateObject();
}

static int mem_write(const cJSON *cfg, void *ctx)
{
    MemCfg *m = ctx;
    cJSON_Delete(m->cfg);
    m->cfg = cJSON_Duplicate(cfg, 1);
    return 0;
}

static void fake_tv_init(FakeTv *tv)
{
    memset(tv, 0, sizeof *tv);
    tv->arc = 1;
    tv->livetv = 1;
    tv->wifi = "Home Wi-Fi";
    tv->wired = 0;
    snprintf(tv->soundOutput, sizeof tv->soundOutput, "external_arc");
    snprintf(tv->eArcSupport, sizeof tv->eArcSupport, "off");
    tv->sleepMinutes = 0;
    snprintf(tv->pictureMode, sizeof tv->pictureMode, "expert1");
    snprintf(tv->eyeComfortMode, sizeof tv->eyeComfortMode, "off");
    snprintf(tv->soundMode, sizeof tv->soundMode, "standard");
    tv->backlight = 47;
    snprintf(tv->energySaving, sizeof tv->energySaving, "off");
    snprintf(tv->gameOptimization, sizeof tv->gameOptimization, "off");
    snprintf(tv->hdrDynamicToneMapping, sizeof tv->hdrDynamicToneMapping, "on");
    tv->has = NULL;
    tv->sdr = 1;
}

static void fake_tv_free(FakeTv *tv)
{
    for (int i = 0; i < tv->ncalls; i++) {
        free(tv->calls[i].uri);
        cJSON_Delete(tv->calls[i].params);
    }
    free(tv->calls);
    tv->calls = NULL;
    tv->ncalls = 0;
    tv->cap_calls = 0;
}

static int tv_has_key(const FakeTv *tv, const char *key)
{
    if (!tv->has) return 1;
    for (int i = 0; tv->has[i]; i++) {
        if (strcmp(tv->has[i], key) == 0) return 1;
    }
    return 0;
}

static void add_ext_vals(cJSON *arr, const char *const *vals, int visible)
{
    for (int i = 0; vals && vals[i]; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "value", vals[i]);
        cJSON_AddBoolToObject(o, "visible", visible);
        cJSON_AddTrueToObject(o, "active");
        cJSON_AddItemToArray(arr, o);
    }
}

static LunaCallId fake_luna_call(const char *uri, const char *params_json, int timeout_ms,
                                 LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)timeout_ms;
    FakeTv *tv = hook_ctx;
    cJSON *params = cJSON_Parse(params_json ? params_json : "{}");
    if (!params) params = cJSON_CreateObject();

    if (tv->ncalls == tv->cap_calls) {
        int ncap = tv->cap_calls ? tv->cap_calls * 2 : 32;
        tv->calls = realloc(tv->calls, (size_t)ncap * sizeof *tv->calls);
        tv->cap_calls = ncap;
    }
    tv->calls[tv->ncalls].uri = strdup(uri);
    tv->calls[tv->ncalls].params = cJSON_Duplicate(params, 1);
    tv->ncalls++;

    for (int i = 0; i < tv->nown; i++) {
        const cJSON *keys = cJSON_GetObjectItemCaseSensitive(params, "keys");
        const char *first = cJSON_GetStringValue(cJSON_GetArrayItem(keys, 0));
        if (!ends_with(uri, tv->own[i].suffix)) continue;
        if (tv->own[i].key && (!first || strcmp(first, tv->own[i].key) != 0)) continue;
        cJSON *o = cJSON_Parse(tv->own[i].json);
        cJSON_Delete(params);
        if (cb) cb(o, ctx);
        cJSON_Delete(o);
        return (LunaCallId)tv->ncalls;
    }

    cJSON *r = cJSON_CreateObject();
    cJSON_AddTrueToObject(r, "returnValue");

    if (ends_with(uri, "/getAllInputStatus")) {
        cJSON_AddBoolToObject(r, "arcDevice", tv->arc);
        cJSON *devs = cJSON_CreateArray();
        cJSON *d1 = cJSON_CreateObject();
        cJSON_AddStringToObject(d1, "id", "HDMI_1");
        cJSON_AddStringToObject(d1, "appId", "com.webos.app.hdmi1");
        cJSON_AddStringToObject(d1, "label", "HDMI 1");
        cJSON_AddFalseToObject(d1, "hdmiPlugIn");
        cJSON_AddItemToArray(devs, d1);
        cJSON *d2 = cJSON_CreateObject();
        cJSON_AddStringToObject(d2, "id", "HDMI_2");
        cJSON_AddStringToObject(d2, "appId", "com.webos.app.hdmi2");
        cJSON_AddStringToObject(d2, "label", "HW-Q990F");
        cJSON_AddStringToObject(d2, "spdProductDescription", "PS5");
        cJSON_AddTrueToObject(d2, "hdmiPlugIn");
        cJSON_AddItemToArray(devs, d2);
        cJSON *d3 = cJSON_CreateObject();
        cJSON_AddStringToObject(d3, "id", "BROKEN");
        cJSON_AddItemToArray(devs, d3);
        cJSON_AddItemToObject(r, "devices", devs);
    } else if (ends_with(uri, "/listApps")) {
        cJSON *apps = cJSON_CreateArray();
        if (tv->livetv) {
            cJSON *a = cJSON_CreateObject();
            cJSON_AddStringToObject(a, "id", "com.webos.app.livetv");
            cJSON_AddItemToArray(apps, a);
        }
        cJSON_AddItemToObject(r, "apps", apps);
    } else if (ends_with(uri, "connectionmanager/getStatus")) {
        cJSON *wifi = cJSON_CreateObject();
        if (tv->wifi && tv->wifi[0]) {
            cJSON_AddStringToObject(wifi, "state", "connected");
            cJSON_AddStringToObject(wifi, "ssid", tv->wifi);
        } else {
            cJSON_AddStringToObject(wifi, "state", "disconnected");
        }
        cJSON *wired = cJSON_CreateObject();
        cJSON_AddStringToObject(wired, "state", tv->wired ? "connected" : "disconnected");
        cJSON_AddItemToObject(r, "wifi", wifi);
        cJSON_AddItemToObject(r, "wired", wired);
    } else if (ends_with(uri, "/getSystemSettingDesc")) {
        const cJSON *keys = cJSON_GetObjectItemCaseSensitive(params, "keys");
        const char *key = cJSON_GetStringValue(cJSON_GetArrayItem(keys, 0));
        if (!key || !tv_has_key(tv, key)) {
            cJSON_DeleteItemFromObjectCaseSensitive(r, "returnValue");
            cJSON_AddFalseToObject(r, "returnValue");
            cJSON_AddStringToObject(r, "errorText", "no such key");
        } else {
            int hdr = strcmp(key, "hdrDynamicToneMapping") == 0;
            cJSON *res_arr = cJSON_CreateArray();
            cJSON *item = cJSON_CreateObject();
            cJSON_AddStringToObject(item, "key", key);
            cJSON *ui = cJSON_CreateObject();
            cJSON_AddBoolToObject(ui, "active", !(tv->sdr && hdr));
            cJSON_AddItemToObject(item, "ui", ui);
            cJSON *values = cJSON_CreateObject();
            if (strcmp(key, "backlight") == 0) {
                cJSON *rng = cJSON_CreateObject();
                cJSON_AddNumberToObject(rng, "min", 0);
                cJSON_AddNumberToObject(rng, "max", 100);
                cJSON_AddNumberToObject(rng, "interval", 1);
                cJSON_AddItemToObject(values, "range", rng);
            } else {
                cJSON *ext = cJSON_CreateArray();
                if (strcmp(key, "pictureMode") == 0) {
                    static const char *const v[] = { "vivid", "normal", "cinema", "filmMaker", "expert1", NULL };
                    static const char *const h[] = { "hdrVivid", NULL };
                    add_ext_vals(ext, v, 1);
                    add_ext_vals(ext, h, 0);
                } else if (strcmp(key, "soundMode") == 0) {
                    static const char *const v[] = { "aiSoundPlus", "standard", "movie", "news", NULL };
                    static const char *const h[] = { "bassBlast", NULL };
                    add_ext_vals(ext, v, 1);
                    add_ext_vals(ext, h, 0);
                } else if (strcmp(key, "energySaving") == 0) {
                    static const char *const v[] = { "auto", "off", "min", "med", "max", "screen_off", NULL };
                    add_ext_vals(ext, v, 1);
                } else if (strcmp(key, "gameOptimization") == 0) {
                    static const char *const v[] = { "on", "off", NULL };
                    add_ext_vals(ext, v, 1);
                } else if (strcmp(key, "hdrDynamicToneMapping") == 0) {
                    static const char *const v[] = { "on", "off", "HGIG", NULL };
                    add_ext_vals(ext, v, 1);
                }
                cJSON_AddItemToObject(values, "arrayExt", ext);
            }
            cJSON_AddItemToObject(item, "values", values);
            cJSON_AddItemToArray(res_arr, item);
            cJSON_AddItemToObject(r, "results", res_arr);
        }
    } else if (ends_with(uri, "/getSystemSettings")) {
        cJSON *set = cJSON_CreateObject();
        const cJSON *keys = cJSON_GetObjectItemCaseSensitive(params, "keys");
        const cJSON *k = NULL;
        cJSON_ArrayForEach(k, keys) {
            const char *kn = cJSON_GetStringValue(k);
            if (!kn) continue;
            if (strcmp(kn, "soundOutput") == 0) cJSON_AddStringToObject(set, kn, tv->soundOutput);
            else if (strcmp(kn, "eArcSupport") == 0) cJSON_AddStringToObject(set, kn, tv->eArcSupport);
            else if (strcmp(kn, "pictureMode") == 0) cJSON_AddStringToObject(set, kn, tv->pictureMode);
            else if (strcmp(kn, "eyeComfortMode") == 0) cJSON_AddStringToObject(set, kn, tv->eyeComfortMode);
            else if (strcmp(kn, "soundMode") == 0) cJSON_AddStringToObject(set, kn, tv->soundMode);
            else if (strcmp(kn, "backlight") == 0) cJSON_AddNumberToObject(set, kn, tv->backlight);
            else if (strcmp(kn, "energySaving") == 0) cJSON_AddStringToObject(set, kn, tv->energySaving);
            else if (strcmp(kn, "gameOptimization") == 0) cJSON_AddStringToObject(set, kn, tv->gameOptimization);
            else if (strcmp(kn, "hdrDynamicToneMapping") == 0) cJSON_AddStringToObject(set, kn, tv->hdrDynamicToneMapping);
        }
        cJSON_AddItemToObject(r, "settings", set);
    } else if (ends_with(uri, "/timer/sleep/getRemainTime")) {
        if (tv->sleepMinutes > 0) {
            cJSON_AddNumberToObject(r, "sleepTimeMinute", tv->sleepMinutes - 1);
            cJSON_AddNumberToObject(r, "sleepTimeSecond", 59);
        } else {
            cJSON_AddNumberToObject(r, "sleepTimeSecond", 0);
        }
    } else if (ends_with(uri, "/timer/sleep/add")) {
        tv->sleepMinutes = (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(params, "sleepTimeMinute"));
    } else if (ends_with(uri, "/setSystemSettings")) {
        const cJSON *set = cJSON_GetObjectItemCaseSensitive(params, "settings");
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, set) {
            if (!it->string) continue;
            if (strcmp(it->string, "soundOutput") == 0 && cJSON_IsString(it))
                snprintf(tv->soundOutput, sizeof tv->soundOutput, "%s", it->valuestring);
            else if (strcmp(it->string, "pictureMode") == 0 && cJSON_IsString(it))
                snprintf(tv->pictureMode, sizeof tv->pictureMode, "%s", it->valuestring);
            else if (strcmp(it->string, "eyeComfortMode") == 0 && cJSON_IsString(it))
                snprintf(tv->eyeComfortMode, sizeof tv->eyeComfortMode, "%s", it->valuestring);
            else if (strcmp(it->string, "soundMode") == 0 && cJSON_IsString(it))
                snprintf(tv->soundMode, sizeof tv->soundMode, "%s", it->valuestring);
            else if (strcmp(it->string, "backlight") == 0 && cJSON_IsNumber(it))
                tv->backlight = (int)it->valuedouble;
            else if (strcmp(it->string, "energySaving") == 0 && cJSON_IsString(it))
                snprintf(tv->energySaving, sizeof tv->energySaving, "%s", it->valuestring);
            else if (strcmp(it->string, "gameOptimization") == 0 && cJSON_IsString(it))
                snprintf(tv->gameOptimization, sizeof tv->gameOptimization, "%s", it->valuestring);
            else if (strcmp(it->string, "hdrDynamicToneMapping") == 0 && cJSON_IsString(it))
                snprintf(tv->hdrDynamicToneMapping, sizeof tv->hdrDynamicToneMapping, "%s", it->valuestring);
        }
    }

    cJSON_Delete(params);
    if (tv->hold && ends_with(uri, tv->hold)) {
        tv->hold = NULL;
        tv->held = r;
        tv->held_cb = cb;
        tv->held_ctx = ctx;
        return (LunaCallId)tv->ncalls;
    }
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return (LunaCallId)tv->ncalls;
}

static void let_go(FakeTv *tv)
{
    cJSON *r = tv->held;
    tv->held = NULL;
    tv->held_cb(r, tv->held_ctx);
    cJSON_Delete(r);
}

typedef struct {
    int done;
    cJSON *res;
    char err[256];
    int has_err;
} SyncRes;

static void own_reply(FakeTv *tv, const char *suffix, const char *key, const char *json)
{
    tv->own[tv->nown].suffix = suffix;
    tv->own[tv->nown].key = key;
    tv->own[tv->nown].json = json;
    tv->nown++;
}

static void capture_res(cJSON *res, const char *err, void *ctx)
{
    SyncRes *s = ctx;
    s->done = 1;
    s->res = res;
    if (err) {
        s->has_err = 1;
        snprintf(s->err, sizeof s->err, "%s", err);
    }
}

static SyncRes sync_state(Control *ctrl)
{
    SyncRes s = { 0 };
    control_state(ctrl, capture_res, &s);
    CHECK(s.done == 1, "state completed");
    return s;
}

static SyncRes sync_act(Control *ctrl, const char *action, const char *value, const cJSON *body)
{
    SyncRes s = { 0 };
    control_act(ctrl, action, value, body, capture_res, &s);
    CHECK(s.done == 1, "act %s completed", action ? action : "");
    return s;
}

static const cJSON *find_by_id(const cJSON *arr, const char *id)
{
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, arr) {
        const char *got = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "id"));
        if (got && strcmp(got, id) == 0) return it;
    }
    return NULL;
}

static Control *make_ctrl(FakeTv *tv, MemCfg *mem, const ControlExtra *extra, int extra_count)
{
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = tv };
    luna_set_test_hooks(&hooks);
    ControlOpts opts = {
        .read_config = mem ? mem_read : NULL,
        .write_config = mem ? mem_write : NULL,
        .config_ctx = mem,
        .extra = extra,
        .extra_count = extra_count
    };
    return control_new(&opts);
}

/* ------------------------------------------------------------------ extra lamp mock */

typedef struct {
    int on;
} LampState;

static void lamp_avail(void *ctx, ControlBoolCb cb, void *cb_ctx) { (void)ctx; cb(1, cb_ctx); }
static void lamp_read(void *ctx, ControlReadCb cb, void *cb_ctx)
{
    LampState *l = ctx;
    cb(1, l->on ? 1 : 0, l->on ? "On" : "Off", NULL, NULL, cb_ctx);
}
static void lamp_run(void *ctx, ControlDoneCb cb, void *cb_ctx)
{
    LampState *l = ctx;
    l->on = !l->on;
    cb(NULL, cb_ctx);
}

/* ------------------------------------------------------------------ 20 tests */

/* The same value, whatever the order of its keys */
static int same_json(const cJSON *got, const char *want)
{
    cJSON *w = cJSON_Parse(want);
    int same = got && w && cJSON_Compare(got, w, 1);
    cJSON_Delete(w);
    return same;
}

static void test_01_panel_state(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    SyncRes s = sync_state(c);
    CHECK(!s.has_err && s.res, "t1 ok");

    const cJSON *net = cJSON_GetObjectItemCaseSensitive(s.res, "network");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(net, "kind")), "wifi", "t1 net kind");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(net, "name")), "Home Wi-Fi", "t1 net name");

    const cJSON *snd = cJSON_GetObjectItemCaseSensitive(s.res, "sound");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(snd, "output")), "external_arc", "t1 snd out");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(snd, "label")), "HDMI ARC", "t1 snd label");
    const cJSON *outs = cJSON_GetObjectItemCaseSensitive(snd, "outputs");
    CHECK(cJSON_GetArraySize(outs) == 2, "t1 2 outputs");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetArrayItem(outs, 0)), "tv_speaker", "t1 out0");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetArrayItem(outs, 1)), "external_arc", "t1 out1");

    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "sleepTimer")), "off", "t1 sleep");

    const cJSON *inp = cJSON_GetObjectItemCaseSensitive(s.res, "inputs");
    CHECK(cJSON_GetArraySize(inp) == 3, "t1 3 inputs (BROKEN skipped)");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 0), "appId")), "com.webos.app.livetv", "t1 inp0");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 0), "label")), "Live TV", "t1 inp0 lbl");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 0), "plugged")), "t1 inp0 plugged");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 1), "label")), "HDMI 1", "t1 inp1 lbl");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 1), "plugged")), "t1 inp1 unplug");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 2), "label")), "HW-Q990F", "t1 inp2 lbl");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 2), "device")), "PS5", "t1 inp2 dev");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, 2), "plugged")), "t1 inp2 plug");
    CHECK(same_json(inp, "[{\"appId\":\"com.webos.app.livetv\",\"label\":\"Live TV\",\"device\":\"\",\"plugged\":true},"
                         "{\"appId\":\"com.webos.app.hdmi1\",\"label\":\"HDMI 1\",\"device\":\"\",\"plugged\":false},"
                         "{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"HW-Q990F\",\"device\":\"PS5\",\"plugged\":true}]"),
          "t1 the inputs, with these fields and no others");

    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_02_network_wired_and_none(void)
{
    FakeTv tv; fake_tv_init(&tv); tv.wifi = ""; tv.wired = 1;
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    SyncRes s = sync_state(c);
    const cJSON *net = cJSON_GetObjectItemCaseSensitive(s.res, "network");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(net, "kind")), "wired", "t2 wired kind");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(net, "name")), "Connected", "t2 wired name");
    cJSON_Delete(s.res);
    control_free(c);

    tv.wired = 0;
    c = make_ctrl(&tv, &mem, NULL, 0);
    s = sync_state(c);
    net = cJSON_GetObjectItemCaseSensitive(s.res, "network");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(net, "kind")), "none", "t2 none kind");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(net, "name")), "Not Connected", "t2 none name");
    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_03_sound_offers_arc_when_asleep(void)
{
    FakeTv tv; fake_tv_init(&tv); tv.arc = 0; snprintf(tv.soundOutput, sizeof tv.soundOutput, "tv_speaker");
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    const cJSON *outs = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(s.res, "sound"), "outputs");
    CHECK(same_json(outs, "[\"tv_speaker\",\"external_arc\"]"), "t3 2 outputs");
    cJSON_Delete(s.res);

    s = sync_act(c, "sound", "next", NULL);
    CHECK(!s.has_err, "t3 act1");
    CHECK_STR(tv.soundOutput, "external_arc", "t3 switched to arc");
    cJSON_Delete(s.res);

    s = sync_act(c, "sound", "next", NULL);
    CHECK(!s.has_err, "t3 act2");
    CHECK_STR(tv.soundOutput, "tv_speaker", "t3 back to tv_speaker");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_04_sound_remembers_other_outputs(void)
{
    FakeTv tv; fake_tv_init(&tv); tv.arc = 0; snprintf(tv.soundOutput, sizeof tv.soundOutput, "bt_soundbar");
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    const cJSON *outs = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(s.res, "sound"), "outputs");
    CHECK(same_json(outs, "[\"tv_speaker\",\"external_arc\",\"bt_soundbar\"]"), "t4 3 outputs");
    cJSON_Delete(s.res);

    const cJSON *saved = cJSON_GetObjectItemCaseSensitive(mem.cfg, "soundOutputs");
    CHECK(cJSON_GetArraySize(saved) == 1, "t4 saved 1");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetArrayItem(saved, 0)), "bt_soundbar", "t4 saved bt");
    control_free(c);

    /* Restart: remembers bt_soundbar even when output is tv_speaker */
    snprintf(tv.soundOutput, sizeof tv.soundOutput, "tv_speaker");
    c = make_ctrl(&tv, &mem, NULL, 0);
    s = sync_state(c);
    outs = cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(s.res, "sound"), "outputs");
    CHECK(same_json(outs, "[\"tv_speaker\",\"external_arc\",\"bt_soundbar\"]"), "t4 after restart 3 outputs");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_05_sound_steps_and_rejects(void)
{
    FakeTv tv; fake_tv_init(&tv); snprintf(tv.soundOutput, sizeof tv.soundOutput, "tv_speaker");
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_act(c, "sound", "next", NULL);
    CHECK(same_json(s.res, "{\"soundOutput\":\"external_arc\"}"), "t5 res: the output, and no more");
    CHECK_STR(tv.soundOutput, "external_arc", "t5 tv");
    cJSON_Delete(s.res);

    s = sync_act(c, "sound", "next", NULL);
    CHECK_STR(tv.soundOutput, "tv_speaker", "t5 back");
    cJSON_Delete(s.res);

    s = sync_act(c, "sound", "loudspeaker", NULL);
    CHECK(s.has_err && strstr(s.err, "not a sound output"), "t5 reject loudspeaker: %s", s.err);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_06_sleep_timer_steps(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    const char *want[] = { "10", "20", "30", "60", "90", "120", "180", "240", "off" };
    for (int i = 0; i < 9; i++) {
        SyncRes s = sync_act(c, "sleepTimer", "next", NULL);
        CHECK(!s.has_err, "t6 step %d ok", i);
        CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "sleepTimer")), want[i], "t6 step %d", i);
        cJSON_Delete(s.res);
    }
    CHECK(tv.sleepMinutes == 0, "t6 off sets 0");
    int saw240 = 0;
    for (int i = 0; i < tv.ncalls; i++) {
        if (strcmp(tv.calls[i].uri, "luna://com.webos.service.tvReservationAgent/timer/sleep/add") == 0
            && (int)cJSON_GetNumberValue(cJSON_GetObjectItemCaseSensitive(tv.calls[i].params, "sleepTimeMinute")) == 240)
            saw240 = 1;
    }
    CHECK(saw240 == 1, "t6 saw add 240");
    SyncRes bad = sync_act(c, "sleepTimer", "45", NULL);
    CHECK(bad.has_err && strstr(bad.err, "sleep timer"), "t6 reject 45: %s", bad.err);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_07_sleep_timer_remain_step(void)
{
    FakeTv tv; fake_tv_init(&tv); tv.sleepMinutes = 47;
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "sleepTimer")), "47", "t7 state 47");
    cJSON_Delete(s.res);

    s = sync_act(c, "sleepTimer", "next", NULL);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "sleepTimer")), "90", "t7 47->90");
    CHECK(tv.sleepMinutes == 90, "t7 tv 90");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_08_earc_label(void)
{
    FakeTv tv; fake_tv_init(&tv); snprintf(tv.eArcSupport, sizeof tv.eArcSupport, "on");
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    SyncRes s = sync_state(c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(s.res, "sound"), "label")), "HDMI eARC", "t8 earc on");
    cJSON_Delete(s.res);
    control_free(c);

    snprintf(tv.eArcSupport, sizeof tv.eArcSupport, "off");
    c = make_ctrl(&tv, &mem, NULL, 0);
    s = sync_state(c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetObjectItemCaseSensitive(s.res, "sound"), "label")), "HDMI ARC", "t8 earc off");
    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_09_input_validation(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_act(c, "input", "com.webos.app.hdmi2", NULL);
    CHECK(!s.has_err, "t9 hdmi2 ok");
    CHECK_STR(tv.calls[tv.ncalls - 1].uri, "luna://com.webos.applicationManager/launch", "t9 launch uri");
    CHECK(same_json(tv.calls[tv.ncalls - 1].params, "{\"id\":\"com.webos.app.hdmi2\"}"), "t9 launch id, alone");
    cJSON_Delete(s.res);

    s = sync_act(c, "input", "com.evil.app", NULL);
    CHECK(s.has_err && strstr(s.err, "not an input"), "t9 evil rejected: %s", s.err);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_10_power_and_screen_off(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_act(c, "powerOff", NULL, NULL);
    CHECK(!s.has_err, "t10 powerOff ok");
    CHECK_STR(tv.calls[tv.ncalls - 1].uri, "luna://com.webos.service.tvpower/power/powerOff", "t10 power uri");
    CHECK(same_json(tv.calls[tv.ncalls - 1].params, "{\"reason\":\"remoteKey\"}"), "t10 reason");
    cJSON_Delete(s.res);

    s = sync_act(c, "screenOff", NULL, NULL);
    CHECK(!s.has_err, "t10 screenOff ok");
    CHECK_STR(tv.calls[tv.ncalls - 1].uri, "luna://com.webos.service.tvpower/power/turnOffScreen", "t10 screen uri");
    CHECK(same_json(tv.calls[tv.ncalls - 1].params, "{\"standbyMode\":\"active\"}"), "t10 active");
    cJSON_Delete(s.res);

    s = sync_act(c, "reboot", NULL, NULL);
    CHECK(s.has_err && strstr(s.err, "unknown action"), "t10 reboot rejected: %s", s.err);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_11_picture_mode(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    const cJSON *pic = cJSON_GetObjectItemCaseSensitive(s.res, "picture");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pic, "mode")), "expert1", "t11 mode");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(pic, "label")), "Expert (Bright)", "t11 label");
    const cJSON *modes = cJSON_GetObjectItemCaseSensitive(pic, "modes");
    CHECK(cJSON_GetArraySize(modes) == 5, "t11 5 modes");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(modes, 1), "label")), "Standard", "t11 normal->Standard");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(modes, 3), "label")), "Filmmaker Mode", "t11 filmMaker");
    CHECK(same_json(pic, "{\"mode\":\"expert1\",\"label\":\"Expert (Bright)\",\"modes\":["
                         "{\"id\":\"vivid\",\"label\":\"Vivid\"},{\"id\":\"normal\",\"label\":\"Standard\"},"
                         "{\"id\":\"cinema\",\"label\":\"Cinema\"},{\"id\":\"filmMaker\",\"label\":\"Filmmaker Mode\"},"
                         "{\"id\":\"expert1\",\"label\":\"Expert (Bright)\"}]}"),
          "t11 the modes, in LG's order and names");
    cJSON_Delete(s.res);

    s = sync_act(c, "pictureMode", "cinema", NULL);
    CHECK(!s.has_err && strcmp(tv.pictureMode, "cinema") == 0, "t11 set cinema");
    cJSON_Delete(s.res);

    s = sync_act(c, "pictureMode", "hdrVivid", NULL);
    CHECK(s.has_err && strstr(s.err, "picture mode"), "t11 reject hdrVivid: %s", s.err);
    CHECK_STR(tv.pictureMode, "cinema", "t11 unchanged");

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_12_eye_comfort(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "eyeComfort")), "off", "t12 off");
    cJSON_Delete(s.res);

    s = sync_act(c, "eyeComfort", "next", NULL);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "eyeComfort")), "on", "t12 on");
    CHECK_STR(tv.eyeComfortMode, "on", "t12 tv on");
    cJSON_Delete(s.res);

    s = sync_act(c, "eyeComfort", "next", NULL);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "eyeComfort")), "off", "t12 off2");
    cJSON_Delete(s.res);

    s = sync_act(c, "eyeComfort", "bright", NULL);
    CHECK(s.has_err && strstr(s.err, "on or off"), "t12 reject bright: %s", s.err);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_13_default_list_and_catalog_availability(void)
{
    static const char *const has[] = { "pictureMode", "soundMode", "backlight", NULL };
    FakeTv tv; fake_tv_init(&tv); tv.has = has;
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    const cJSON *ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    const char *want[] = { "power:large", "network:wide", "screenOff:wide", "sound:wide", "sleepTimer:wide",
        "pictureMode:wide", "eyeComfort:wide", "inputs:small", "recents:small", "accessibility:small", "settings:small" };
    CHECK(cJSON_GetArraySize(ctrls) == 11, "t13 11 default controls");
    for (int i = 0; i < 11; i++) {
        const cJSON *it = cJSON_GetArrayItem(ctrls, i);
        char got[64];
        snprintf(got, sizeof got, "%s:%s",
                 cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "id")),
                 cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "size")));
        CHECK_STR(got, want[i], "t13 ctrl %d", i);
    }

    const cJSON *cat = cJSON_GetObjectItemCaseSensitive(s.res, "catalog");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "soundMode"), "available")), "t13 soundMode avail");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "brightness"), "available")), "t13 brightness avail");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "energySaving"), "available")), "t13 energySaving !avail");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "toneMapping"), "available")), "t13 toneMapping !avail");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "power"), "placed")), "t13 power placed");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "soundMode"), "placed")), "t13 soundMode !placed");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "settings"), "pinned")), "t13 settings pinned");

    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_14_clean_saved_list(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    cJSON *in = cJSON_Parse("[{\"id\":\"nothing\"},{\"id\":\"sound\",\"size\":\"large\"},{\"id\":\"sound\",\"size\":\"wide\"},{\"id\":\"recents\",\"size\":\"wide\"}]");
    cJSON *out = control_clean(c, in);
    CHECK(cJSON_GetArraySize(out) == 3, "t14 cleaned 3");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(out, 0), "id")), "sound", "t14 0 id");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(out, 0), "size")), "wide", "t14 0 size");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(out, 1), "id")), "recents", "t14 1 id");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(out, 1), "size")), "small", "t14 1 size");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(out, 2), "id")), "settings", "t14 2 id");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(out, 2), "size")), "small", "t14 2 size");
    CHECK(same_json(out, "[{\"id\":\"sound\",\"size\":\"wide\"},{\"id\":\"recents\",\"size\":\"small\"},"
                         "{\"id\":\"settings\",\"size\":\"small\"}]"), "t14 ids and sizes, no more");
    cJSON_Delete(in);
    cJSON_Delete(out);

    cJSON *empty = cJSON_CreateArray();
    out = control_clean(c, empty);
    CHECK(cJSON_GetArraySize(out) == 11, "t14 empty -> default 11");
    cJSON_Delete(empty);
    cJSON_Delete(out);

    cJSON *str = cJSON_CreateString("not a list");
    out = control_clean(c, str);
    CHECK(cJSON_GetArraySize(out) == 11, "t14 non-array -> default 11");
    cJSON_Delete(str);
    cJSON_Delete(out);

    const char *many_ids[] = { "power", "network", "screenOff", "sound", "sleepTimer", "pictureMode", "eyeComfort",
        "soundMode", "brightness", "energySaving", "gameOptimizer", "toneMapping", "recents", "accessibility", "settings" };
    cJSON *many = cJSON_CreateArray();
    for (size_t i = 0; i < sizeof many_ids / sizeof many_ids[0]; i++) {
        cJSON *o = cJSON_CreateObject();
        cJSON_AddStringToObject(o, "id", many_ids[i]);
        cJSON_AddStringToObject(o, "size", strcmp(many_ids[i], "power") == 0 ? "large" : "wide");
        cJSON_AddItemToArray(many, o);
    }
    out = control_clean(c, many);
    int units = 0;
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, out) {
        const char *sz = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(it, "size"));
        units += strcmp(sz, "large") == 0 ? 4 : strcmp(sz, "wide") == 0 ? 2 : 1;
    }
    CHECK(units <= 28, "t14 capped at 28 units (got %d)", units);
    CHECK(find_by_id(out, "settings") != NULL, "t14 settings preserved");
    cJSON_Delete(many);
    cJSON_Delete(out);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_15_layout_save_read_reset(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    cJSON *body = cJSON_Parse("{\"controls\":[{\"id\":\"soundMode\",\"size\":\"small\"},{\"id\":\"power\",\"size\":\"small\"}]}");
    SyncRes s = sync_act(c, "layout", NULL, body);
    CHECK(!s.has_err, "t15 layout ok");
    cJSON_Delete(s.res);
    cJSON_Delete(body);

    const cJSON *saved = cJSON_GetObjectItemCaseSensitive(mem.cfg, "controlCenter");
    CHECK(cJSON_GetArraySize(saved) == 3, "t15 saved 3");
    CHECK(same_json(saved, "[{\"id\":\"soundMode\",\"size\":\"small\"},{\"id\":\"power\",\"size\":\"small\"},"
                           "{\"id\":\"settings\",\"size\":\"small\"}]"), "t15 saved, with Settings pinned");

    s = sync_state(c);
    const cJSON *ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    CHECK(cJSON_GetArraySize(ctrls) == 3, "t15 state 3");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 0), "id")), "soundMode", "t15 0");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 1), "id")), "power", "t15 1");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 2), "id")), "settings", "t15 2");
    cJSON_Delete(s.res);

    s = sync_act(c, "reset", NULL, NULL);
    CHECK(!s.has_err, "t15 reset ok");
    CHECK(cJSON_GetObjectItemCaseSensitive(mem.cfg, "controlCenter") == NULL, "t15 controlCenter deleted");
    cJSON_Delete(s.res);

    s = sync_state(c);
    CHECK(cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(s.res, "controls")) == 11, "t15 default 11");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_16_steppers_and_brightness(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"soundMode\",\"size\":\"wide\"},{\"id\":\"brightness\",\"size\":\"wide\"},{\"id\":\"energySaving\",\"size\":\"wide\"}]}") };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    const cJSON *ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 0), "value")), "Standard", "t16 soundMode");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 1), "value")), "47", "t16 brightness");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 2), "value")), "Off", "t16 energy");
    cJSON_Delete(s.res);

    s = sync_act(c, "run", "soundMode", NULL); cJSON_Delete(s.res);
    CHECK_STR(tv.soundMode, "movie", "t16 soundMode movie");
    s = sync_act(c, "run", "soundMode", NULL); cJSON_Delete(s.res);
    s = sync_act(c, "run", "soundMode", NULL); cJSON_Delete(s.res);
    CHECK_STR(tv.soundMode, "aiSoundPlus", "t16 wraps skipping hidden");

    int saw_movie = 0;
    for (int i = 0; i < tv.ncalls; i++) {
        if (ends_with(tv.calls[i].uri, "/setSystemSettings")) {
            const char *cat = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tv.calls[i].params, "category"));
            const cJSON *st = cJSON_GetObjectItemCaseSensitive(tv.calls[i].params, "settings");
            const char *sm = st ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(st, "soundMode")) : NULL;
            if (cat && strcmp(cat, "sound") == 0 && sm && strcmp(sm, "movie") == 0) saw_movie = 1;
        }
    }
    CHECK(saw_movie == 1, "t16 setSystemSettings movie");

    s = sync_act(c, "run", "brightness", NULL); cJSON_Delete(s.res);
    CHECK(tv.backlight == 60, "t16 47->60 (got %d)", tv.backlight);
    tv.backlight = 100;
    s = sync_act(c, "run", "brightness", NULL); cJSON_Delete(s.res);
    CHECK(tv.backlight == 20, "t16 100->20 (got %d)", tv.backlight);

    snprintf(tv.energySaving, sizeof tv.energySaving, "max");
    s = sync_act(c, "run", "energySaving", NULL); cJSON_Delete(s.res);
    CHECK_STR(tv.energySaving, "auto", "t16 energy skips screen_off");

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_17_switches_and_not_available(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"gameOptimizer\",\"size\":\"wide\"},{\"id\":\"toneMapping\",\"size\":\"wide\"}]}") };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_act(c, "run", "gameOptimizer", NULL);
    CHECK(!s.has_err && strcmp(tv.gameOptimization, "on") == 0, "t17 game on");
    cJSON_Delete(s.res);

    s = sync_state(c);
    const cJSON *ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 0), "on")), "t17 game on true");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 0), "value")), "On", "t17 game On");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 1), "available")), "t17 toneMapping !avail");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 1), "value")), "Not Available", "t17 Not Available");
    cJSON_Delete(s.res);

    s = sync_act(c, "run", "toneMapping", NULL);
    CHECK(s.has_err && strstr(s.err, "can't be changed now"), "t17 reject toneMapping: %s", s.err);

    s = sync_act(c, "run", "power", NULL);
    CHECK(s.has_err && strstr(s.err, "steps or switches"), "t17 reject power: %s", s.err);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_18_on_tristate_glyphs(void)
{
    FakeTv tv; fake_tv_init(&tv); tv.sleepMinutes = 30;
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"network\",\"size\":\"wide\"},{\"id\":\"sleepTimer\",\"size\":\"wide\"},{\"id\":\"sound\",\"size\":\"wide\"},{\"id\":\"eyeComfort\",\"size\":\"wide\"},{\"id\":\"energySaving\",\"size\":\"wide\"},{\"id\":\"gameOptimizer\",\"size\":\"wide\"},{\"id\":\"soundMode\",\"size\":\"wide\"},{\"id\":\"brightness\",\"size\":\"wide\"},{\"id\":\"power\",\"size\":\"large\"}]}") };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    const cJSON *ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "network"), "on")), "t18 net true");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "sleepTimer"), "on")), "t18 sleep true");
    CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "sound"), "on")), "t18 sound true");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "eyeComfort"), "on")), "t18 eye false");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "energySaving"), "on")), "t18 energy false");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "gameOptimizer"), "on")), "t18 game false");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "soundMode"), "on")), "t18 soundMode null");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "brightness"), "on")), "t18 brightness null");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "power"), "on")), "t18 power null");
    CHECK(cJSON_IsNull(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "settings"), "on")), "t18 settings null");
    CHECK(cJSON_GetArraySize(ctrls) == 10, "t18 those ten controls");
    cJSON_Delete(s.res);
    control_free(c);

    tv.wifi = ""; tv.sleepMinutes = 0; snprintf(tv.soundOutput, sizeof tv.soundOutput, "tv_speaker");
    c = make_ctrl(&tv, &mem, NULL, 0);
    s = sync_state(c);
    ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "network"), "on")), "t18 net false");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "sleepTimer"), "on")), "t18 sleep false");
    CHECK(cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "sound"), "on")), "t18 sound false");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_19_extra_controls(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"lamp\",\"size\":\"wide\"}]}") };
    LampState lamp = { 0 };
    ControlExtra extra = {
        .id = "lamp", .title = "Lamp", .kind = "switch", .icon = "ambient",
        .group = "Ambient Light", .sizes = { "wide", NULL },
        .ctx = &lamp, .available = lamp_avail, .read = lamp_read, .run = lamp_run
    };
    Control *c = make_ctrl(&tv, &mem, &extra, 1);

    SyncRes s = sync_state(c);
    const cJSON *cat = cJSON_GetObjectItemCaseSensitive(s.res, "catalog");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "lamp"), "group")),
              "Ambient Light", "t19 lamp group");
    cJSON_Delete(s.res);

    s = sync_act(c, "run", "lamp", NULL);
    CHECK(!s.has_err, "t19 run lamp");
    cJSON_Delete(s.res);

    s = sync_state(c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
        cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(s.res, "controls"), 0), "value")), "On", "t19 lamp On");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static void test_20_short_and_full_names(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"brightness\",\"size\":\"wide\"},{\"id\":\"lamp\",\"size\":\"wide\"},{\"id\":\"network\",\"size\":\"wide\"}]}") };
    LampState lamp = { 0 };
    ControlExtra extra = {
        .id = "lamp", .title = "Ambient Light Strip", .short_title = "Lamp",
        .kind = "switch", .icon = "ambient", .group = "Ambient Light", .sizes = { "wide", NULL },
        .ctx = &lamp, .available = lamp_avail, .read = lamp_read, .run = lamp_run
    };
    Control *c = make_ctrl(&tv, &mem, &extra, 1);

    SyncRes s = sync_state(c);
    const cJSON *ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    const cJSON *cat = cJSON_GetObjectItemCaseSensitive(s.res, "catalog");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "brightness"), "title")), "Brightness", "t20 br title");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "brightness"), "name")), "OLED Brightness", "t20 br name");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "lamp"), "title")), "Lamp", "t20 lamp title");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "lamp"), "name")), "Ambient Light Strip", "t20 lamp name");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "network"), "title")), "Wi-Fi", "t20 net title");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(ctrls, "network"), "name")), "Wi-Fi", "t20 net name");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(find_by_id(cat, "brightness"), "title")), "OLED Brightness", "t20 gallery full name");
    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);

    tv.wifi = ""; tv.wired = 1;
    mem.cfg = cJSON_Parse("{\"controlCenter\":[{\"id\":\"network\",\"size\":\"wide\"}]}");
    c = make_ctrl(&tv, &mem, NULL, 0);
    s = sync_state(c);
    ctrls = cJSON_GetObjectItemCaseSensitive(s.res, "controls");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 0), "title")), "Ethernet", "t20 wired title");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 0), "name")), "Ethernet", "t20 wired name");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(ctrls, 0), "icon")), "ethernet", "t20 wired icon");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static const char *body_error(Control *c, const char *json, char *buf, size_t cap)
{
    cJSON *body = cJSON_Parse(json);
    SyncRes s = { 0 };
    control_act_body(c, body, capture_res, &s);
    CHECK(s.done == 1, "%s answered once", json);
    cJSON_Delete(body);
    cJSON_Delete(s.res);
    snprintf(buf, cap, "%s", s.has_err ? s.err : "(no error)");
    return buf;
}

/* a value of another type than the name asked for is said as it came, and matches nothing */
static void test_21_values_as_they_came(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    char e[256];

    CHECK_STR(body_error(c, "{\"action\":\"pictureMode\",\"value\":123}", e, sizeof e),
              "not a picture mode the TV offers now: 123", "t21 number");
    CHECK_STR(body_error(c, "{\"action\":\"sound\",\"value\":0}", e, sizeof e), "not a sound output: ", "t21 zero");
    CHECK_STR(body_error(c, "{\"action\":\"sound\",\"value\":true}", e, sizeof e), "not a sound output: true", "t21 true");
    CHECK_STR(body_error(c, "{\"action\":\"input\",\"value\":null}", e, sizeof e), "not an input: null", "t21 null");
    CHECK_STR(body_error(c, "{\"action\":\"input\"}", e, sizeof e), "not an input: undefined", "t21 missing");
    CHECK_STR(body_error(c, "{\"action\":\"input\",\"value\":{}}", e, sizeof e), "not an input: [object Object]", "t21 object");
    CHECK_STR(body_error(c, "{\"action\":\"run\"}", e, sizeof e), "not a control that steps or switches: undefined", "t21 run");
    CHECK_STR(body_error(c, "{\"action\":\"run\",\"value\":[\"power\",2]}", e, sizeof e),
              "not a control that steps or switches: power,2", "t21 run array");
    CHECK_STR(body_error(c, "{\"action\":\"eyeComfort\",\"value\":true}", e, sizeof e), "Eye Comfort is on or off", "t21 eye");
    CHECK_STR(body_error(c, "{\"action\":7}", e, sizeof e), "unknown action: 7", "t21 action number");
    CHECK_STR(body_error(c, "{}", e, sizeof e), "unknown action: ", "t21 no action");

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

/* what the TV says as numbers or strings is read as a page's script reads it */
static void test_22_replies_of_other_types(void)
{
    FakeTv tv; fake_tv_init(&tv);
    own_reply(&tv, "/getAllInputStatus", NULL, "{\"returnValue\":true,\"devices\":["
        "{\"id\":\"A\",\"appId\":7,\"hdmiPlugIn\":1},"
        "{\"appId\":\"com.webos.app.hdmi3\",\"spdProductDescription\":\"\",\"hdmiPlugIn\":0}]}");
    own_reply(&tv, "/getSystemSettingDesc", "pictureMode", "{\"returnValue\":true,\"results\":[{\"values\":{\"arrayExt\":["
        "{\"value\":2,\"visible\":1,\"active\":\"yes\"},{\"value\":\"cinema\",\"visible\":0,\"active\":true},"
        "{\"value\":\"vivid\",\"visible\":true,\"active\":1}]}}]}");
    own_reply(&tv, "/timer/sleep/getRemainTime", NULL,
              "{\"returnValue\":true,\"sleepTimeMinute\":\"46\",\"sleepTimeSecond\":\"59\"}");
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"soundMode\",\"size\":\"wide\"}]}") };
    own_reply(&tv, "/getSystemSettings", "soundMode", "{\"returnValue\":true,\"settings\":{\"soundMode\":null}}");
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "sleepTimer")), "47", "t22 sleep");
    const cJSON *inp = cJSON_GetObjectItemCaseSensitive(s.res, "inputs");
    char *got = cJSON_PrintUnformatted(inp);
    CHECK_STR(got, "[{\"appId\":\"com.webos.app.livetv\",\"label\":\"Live TV\",\"device\":\"\",\"plugged\":true},"
                   "{\"appId\":7,\"label\":\"A\",\"device\":\"\",\"plugged\":true},"
                   "{\"appId\":\"com.webos.app.hdmi3\",\"device\":\"\",\"plugged\":false}]", "t22 inputs");
    free(got);
    got = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(cJSON_GetObjectItemCaseSensitive(s.res, "picture"), "modes"));
    CHECK_STR(got, "[{\"id\":2,\"label\":\"2\"},{\"id\":\"vivid\",\"label\":\"Vivid\"}]", "t22 modes");
    free(got);
    const cJSON *first = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(s.res, "controls"), 0);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(first, "value")), "null", "t22 null setting");
    cJSON_Delete(s.res);

    /* a number is a mode's name only as a number */
    char e[256];
    CHECK_STR(body_error(c, "{\"action\":\"pictureMode\",\"value\":\"2\"}", e, sizeof e),
              "not a picture mode the TV offers now: 2", "t22 string 2");
    CHECK_STR(body_error(c, "{\"action\":\"pictureMode\",\"value\":2}", e, sizeof e), "(no error)", "t22 number 2");
    const cJSON *p = tv.calls[tv.ncalls - 1].params;
    got = cJSON_PrintUnformatted(cJSON_GetObjectItemCaseSensitive(p, "settings"));
    CHECK_STR(got, "{\"pictureMode\":2}", "t22 sent as a number");
    free(got);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

/* a range steps from a level told as a string, and from nothing it goes to the first */
static void test_23_brightness_from_a_string(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    own_reply(&tv, "/getSystemSettings", "backlight", "{\"returnValue\":true,\"settings\":{\"backlight\":\"47\"}}");
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    SyncRes s = sync_act(c, "run", "brightness", NULL);
    CHECK(!s.has_err, "t23 ran: %s", s.err);
    cJSON_Delete(s.res);
    CHECK(tv.backlight == 60, "t23 47 goes to 60 (got %d)", tv.backlight);
    tv.nown = 0;
    own_reply(&tv, "/getSystemSettings", "backlight", "{\"returnValue\":false}");
    s = sync_act(c, "run", "brightness", NULL);
    cJSON_Delete(s.res);
    CHECK(tv.backlight == 20, "t23 nothing to go from: the first level (got %d)", tv.backlight);
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

/* HDMI 2 as an LG G4 (webOS 10.3.1) says it: a Marantz receiver, and a player behind it. player and port
 * patch the player's and the port's fields; a field of "-" is taken away. */
static void apply_patch(cJSON *o, const char *patch)
{
    cJSON *p = cJSON_Parse(patch ? patch : "{}");
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, p) {
        cJSON_DeleteItemFromObjectCaseSensitive(o, it->string);
        if (!cJSON_IsString(it) || strcmp(it->valuestring, "-") != 0)
            cJSON_AddItemToObject(o, it->string, cJSON_Duplicate(it, 1));
    }
    cJSON_Delete(p);
}

static char *receiver(const char *player, const char *port)
{
    cJSON *r = cJSON_Parse("{\"returnValue\":true,\"arcDevice\":true,\"devices\":[{\"id\":\"HDMI_2\","
        "\"appId\":\"com.webos.app.hdmi2\",\"label\":\"SR6010\",\"spdProductDescription\":\"SR6010\",\"hdmiPlugIn\":true,"
        "\"subList\":[{\"id\":\"SIMPLINK\",\"uniqueId\":3,\"depth\":1,\"osdName\":\"AV Receiver\",\"cecPower\":\"On\"},"
        "{\"id\":\"SIMPLINK\",\"uniqueId\":5,\"depth\":1,\"osdName\":\"SR6010\",\"cecPower\":\"On\"},"
        "{\"id\":\"SIMPLINK\",\"uniqueId\":11,\"depth\":2,\"osdName\":\"Z9X 8K\",\"cecPower\":\"On\",\"physicalAddress\":8960},"
        "{\"id\":\"URCU\",\"brandName\":\"Z9X\"}]}]}");
    cJSON *dev = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(r, "devices"), 0);
    apply_patch(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(dev, "subList"), 2), player);
    apply_patch(dev, port);
    char *s = cJSON_PrintUnformatted(r);
    cJSON_Delete(r);
    return s;
}

/* the inputs after Live TV, as their appIds */
static const char *behind_ids(FakeTv *tv, const char *player, const char *port, char *buf, size_t cap)
{
    char *reply = receiver(player, port);
    tv->nown = 0;
    own_reply(tv, "/getAllInputStatus", NULL, reply);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(tv, &mem, NULL, 0);
    SyncRes s = sync_state(c);
    const cJSON *inp = cJSON_GetObjectItemCaseSensitive(s.res, "inputs");
    buf[0] = '\0';
    for (int i = 1; i < cJSON_GetArraySize(inp); i++) {
        const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(inp, i), "appId"));
        snprintf(buf + strlen(buf), cap - strlen(buf), "%s%s", buf[0] ? " " : "", id ? id : "?");
    }
    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);
    tv->nown = 0;
    free(reply);
    return buf;
}

static void test_24_behind_a_receiver(void)
{
    FakeTv tv; fake_tv_init(&tv);
    char *reply = receiver(NULL, NULL);
    own_reply(&tv, "/getAllInputStatus", NULL, reply);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);

    SyncRes s = sync_state(c);
    cJSON *inp = cJSON_GetObjectItemCaseSensitive(s.res, "inputs");
    cJSON_DeleteItemFromArray(inp, 0); /* Live TV */
    char *got = cJSON_PrintUnformatted(inp);
    CHECK_STR(got, "[{\"appId\":\"com.webos.app.hdmi2\",\"label\":\"SR6010\",\"device\":\"\",\"plugged\":true},"
                   "{\"appId\":\"com.webos.app.hdmi2#11#2300\",\"label\":\"Z9X 8K\",\"device\":\"\",\"plugged\":true}]",
              "t24 the port, then what's behind it");
    free(got);
    cJSON_Delete(s.res);

    s = sync_act(c, "input", "com.webos.app.hdmi2#11#2300", NULL);
    CHECK(!s.has_err, "t24 opens: %s", s.err);
    cJSON_Delete(s.res);
    CHECK_STR(tv.calls[tv.ncalls - 1].uri, "luna://com.webos.applicationManager/launch", "t24 launch");
    got = cJSON_PrintUnformatted(tv.calls[tv.ncalls - 1].params);
    CHECK_STR(got, "{\"id\":\"com.webos.app.hdmi2\",\"params\":{\"id\":\"uniqueId\",\"value\":\"11\",\"PhysicalAddress\":\"2300\"}}",
              "t24 as LG opens it");
    free(got);
    s = sync_act(c, "input", "com.webos.app.hdmi2#12#2400", NULL);
    CHECK(s.has_err && strcmp(s.err, "not an input: com.webos.app.hdmi2#12#2400") == 0, "t24 only one it lists: %s", s.err);

    control_free(c);
    cJSON_Delete(mem.cfg);
    free(reply);
    fake_tv_free(&tv);
}

static void test_25_behind_a_receiver_left_out(void)
{
    FakeTv tv; fake_tv_init(&tv);
    char b[256];
    CHECK_STR(behind_ids(&tv, "{\"cecPower\":\"Off\"}", NULL, b, sizeof b), "com.webos.app.hdmi2", "t25 off");
    CHECK_STR(behind_ids(&tv, "{\"osdName\":\"\"}", NULL, b, sizeof b), "com.webos.app.hdmi2", "t25 no name");
    CHECK_STR(behind_ids(&tv, "{\"uniqueId\":\"-\"}", NULL, b, sizeof b), "com.webos.app.hdmi2", "t25 no id");
    CHECK_STR(behind_ids(&tv, "{\"uniqueId\":1.5}", NULL, b, sizeof b), "com.webos.app.hdmi2", "t25 not a whole id");
    CHECK_STR(behind_ids(&tv, "{\"uniqueId\":\"11\"}", NULL, b, sizeof b), "com.webos.app.hdmi2", "t25 id as a string");
    CHECK_STR(behind_ids(&tv, "{\"depth\":1}", NULL, b, sizeof b), "com.webos.app.hdmi2", "t25 not behind");
    CHECK_STR(behind_ids(&tv, NULL, "{\"hdmiPlugIn\":false}", b, sizeof b), "com.webos.app.hdmi2", "t25 unplugged");
    CHECK_STR(behind_ids(&tv, "{\"physicalAddress\":\"-\"}", NULL, b, sizeof b),
              "com.webos.app.hdmi2 com.webos.app.hdmi2#11#", "t25 no address: its id alone");
    CHECK_STR(behind_ids(&tv, "{\"cecPower\":\"-\"}", NULL, b, sizeof b),
              "com.webos.app.hdmi2 com.webos.app.hdmi2#11#2300", "t25 webOS 9 gives no cecPower");
    fake_tv_free(&tv);

    /* what the launch takes, whoever asks (POST /api/launch too) */
    static const struct { const char *id, *want; } launch[] = {
        { "netflix", "{\"id\":\"netflix\"}" },
        { "com.webos.app.hdmi3#11#2300", "{\"id\":\"com.webos.app.hdmi3\",\"params\":{\"id\":\"uniqueId\",\"value\":\"11\",\"PhysicalAddress\":\"2300\"}}" },
        { "a_b.c-d#1#", "{\"id\":\"a_b.c-d\",\"params\":{\"id\":\"uniqueId\",\"value\":\"1\"}}" },
        { "a#1#23G", "{\"id\":\"a#1#23G\"}" },
        { "a#1#23#", "{\"id\":\"a#1#23#\"}" },
        { "a##23", "{\"id\":\"a##23\"}" },
        { "#1#23", "{\"id\":\"#1#23\"}" },
        { "a b#1#23", "{\"id\":\"a b#1#23\"}" },
        { "", "{\"id\":\"\"}" },
        { NULL, "{}" },
    };
    for (size_t i = 0; i < sizeof launch / sizeof launch[0]; i++) {
        cJSON *p = control_input_launch(launch[i].id);
        char *got = cJSON_PrintUnformatted(p);
        CHECK_STR(got, launch[i].want, "t25 launch %s", launch[i].id ? launch[i].id : "(null)");
        free(got);
        cJSON_Delete(p);
    }
}

/* every word of an answer that a screen shows, not looked up: with a language whose every text is between
 * ‹ and ›, one without them was never looked up */
static void unmarked(const cJSON *o, StrBuf *out)
{
    static const char *const shown[] = { "title", "name", "value", "group", "label", "about", "body", "desc",
                                         "summary", "message" };
    static const char *const own[] = { "", "Home+", "HDMI ARC", "HDMI 1", "HW-Q990F", "PS5", "Home Wi-Fi" };
    const cJSON *v;
    cJSON_ArrayForEach(v, o) {
        if (cJSON_IsString(v) && o->type != cJSON_Array && v->string) {
            int word = 0, ours = strncmp(v->valuestring, "‹", strlen("‹")) == 0;
            for (size_t i = 0; i < sizeof shown / sizeof *shown; i++) word |= !strcmp(v->string, shown[i]);
            for (size_t i = 0; i < sizeof own / sizeof *own; i++) ours |= !strcmp(v->valuestring, own[i]);
            ours |= v->valuestring[0] && !v->valuestring[strspn(v->valuestring, "0123456789")];
            if (word && !ours) sb_printf(out, "[%s=%s] ", v->string, v->valuestring);
        } else {
            unmarked(v, out);
        }
    }
}

static void test_26_in_a_language(void)
{
    cJSON *strings = cJSON_CreateObject();
    const char *funcs[] = { "tr", "tn", "problem" };
    const char *sources[] = { "src/control.c", "service/src/control.c" };
    size_t len = 0;
    char *src = NULL;
    for (size_t i = 0; i < 2 && !src; i++) src = read_file_all(sources[i], 1 << 20, &len);
    CHECK(src != NULL, "t26 control.c");
    char **texts = NULL;
    int n = 0;
    if (src) lang_texts_in(src, funcs, 3, &texts, &n);
    CHECK(n > 40, "t26 %d texts", n);
    for (int i = 0; i < n; i++) {
        char *marked = lang_fmt_dup("‹%s›", texts[i]);
        if (marked && !cJSON_GetObjectItemCaseSensitive(strings, texts[i]))
            cJSON_AddStringToObject(strings, texts[i], marked);
        free(marked);
    }
    cJSON *file = cJSON_CreateObject();
    cJSON_AddStringToObject(file, "name", "Every text");
    cJSON_AddStringToObject(file, "status", "draft");
    cJSON_AddItemToObject(file, "strings", strings);
    char *json = cJSON_PrintUnformatted(file);
    char dir[] = "/tmp/homeplus-ctrl-words-XXXXXX", path[128];
    CHECK(mkdtemp(dir) != NULL, "t26 dir");
    snprintf(path, sizeof path, "%s/qps.json", dir);
    write_file_atomic(path, json, strlen(json), 0600);

    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"power\"},{\"id\":\"screenOff\"},{\"id\":\"network\"},"
        "{\"id\":\"sleepTimer\"},{\"id\":\"inputs\"},{\"id\":\"sound\"},{\"id\":\"pictureMode\"},{\"id\":\"eyeComfort\"},"
        "{\"id\":\"soundMode\"},{\"id\":\"brightness\"},{\"id\":\"energySaving\"},{\"id\":\"gameOptimizer\"},"
        "{\"id\":\"toneMapping\"},{\"id\":\"recents\"},{\"id\":\"accessibility\"},{\"id\":\"settings\"}]}") };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    SyncRes s = sync_state(c);
    char *english = cJSON_PrintUnformatted(s.res);
    int catalog = cJSON_GetArraySize(cJSON_GetObjectItemCaseSensitive(s.res, "catalog"));
    cJSON_Delete(s.res);
    CHECK(lang_use("qps", dir) == 1, "t26 language");
    s = sync_state(c);
    StrBuf left;
    sb_init(&left);
    unmarked(s.res, &left);
    CHECK(left.len == 0, "t26 never looked up: %s", left.data ? left.data : "");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(
                  find_by_id(cJSON_GetObjectItemCaseSensitive(s.res, "controls"), "power"), "title")),
              "‹Power Off›", "t26 a title");
    cJSON *entries = cJSON_GetObjectItemCaseSensitive(s.res, "catalog"), *entry;
    CHECK(cJSON_GetArraySize(entries) == catalog, "t26 as many in the catalog");
    int own_group = 0;
    cJSON_ArrayForEach(entry, entries) {
        const char *group = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(entry, "group"));
        own_group |= group && !strcmp(group, "Home+");
    }
    CHECK(own_group, "t26 a group named for Home+ is a name");
    sb_free(&left);
    cJSON_Delete(s.res);
    lang_clear();
    s = sync_state(c);
    char *back = cJSON_PrintUnformatted(s.res);
    CHECK_STR(back, english, "t26 English again, to the byte");
    free(back);
    free(english);
    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
    lang_free_texts(texts, n);
    free(src);
    free(json);
    cJSON_Delete(file);
    rm_rf(dir);
}

/* webOS 4 has no sleep timer of LG's: its tile says so. webOS 4.0's screen is an older service's to turn off, whose error
 * then means that it did; what it, or a newer TV, can't do is said as the TV said it. */
static void test_27_webos_4(void)
{
    static const char NO_METHOD[] = "{\"returnValue\":false,\"errorCode\":-1,\"errorText\":\"Unknown method \\\"turnOffScreen\\\" for category \\\"/\\\"\"}";
    static const struct { const char *tvpower, *older, *said; } OFF[] = {
        { NO_METHOD, "{\"returnValue\":false,\"errorCode\":\"POWER_ERROR_0005\",\"errorText\":\"off already\"}", NULL },
        { NO_METHOD, "{\"returnValue\":true}", NULL },
        { NO_METHOD, "{\"returnValue\":false,\"errorCode\":\"POWER_ERROR_0001\",\"errorText\":\"not in standby\"}", "not in standby" },
        { "{\"returnValue\":false,\"errorText\":\"the screen is off\"}", NO_METHOD, "the screen is off" },
        { "{\"returnValue\":false,\"errorText\":\"the screen is off\"}",
          "{\"returnValue\":false,\"errorText\":\"Service does not exist: com.webos.service.tv.power.\"}", "the screen is off" },
    };
    for (size_t i = 0; i < sizeof OFF / sizeof *OFF; i++) {
        FakeTv tv; fake_tv_init(&tv);
        MemCfg mem = { cJSON_CreateObject() };
        Control *c = make_ctrl(&tv, &mem, NULL, 0);
        own_reply(&tv, ".tvpower/power/turnOffScreen", NULL, OFF[i].tvpower);
        own_reply(&tv, ".tv.power/turnOffScreen", NULL, OFF[i].older);
        SyncRes s = sync_act(c, "screenOff", NULL, NULL);
        CHECK(s.done == 1 && s.has_err == (OFF[i].said != NULL), "t27 screen off %zu: %s", i, s.has_err ? s.err : "done");
        if (OFF[i].said) CHECK_STR(s.err, OFF[i].said, "t27 what went wrong %zu", i);
        CHECK(tv.ncalls == 2, "t27 asked %d", tv.ncalls);
        CHECK_STR(tv.calls[tv.ncalls - 1].uri, "luna://com.webos.service.tv.power/turnOffScreen", "t27 the older service");
        CHECK(same_json(tv.calls[tv.ncalls - 1].params, "{\"standbyMode\":\"active\"}"), "t27 active");
        cJSON_Delete(s.res);
        control_free(c);
        cJSON_Delete(mem.cfg);
        fake_tv_free(&tv);
    }

    static const struct { const char *timer; int there; } TIMER[] = {
        { "{\"returnValue\":false,\"errorCode\":-1,\"errorText\":\"Service does not exist: com.webos.service.tvReservationAgent.\"}", 0 },
        { "{\"returnValue\":false,\"errorText\":\"no answer from luna://com.webos.service.tvReservationAgent/timer/sleep/getRemainTime\"}", 1 },
    };
    for (size_t i = 0; i < sizeof TIMER / sizeof *TIMER; i++) {
        FakeTv tv; fake_tv_init(&tv);
        MemCfg mem = { cJSON_CreateObject() };
        Control *c = make_ctrl(&tv, &mem, NULL, 0);
        own_reply(&tv, "/timer/sleep/getRemainTime", NULL, TIMER[i].timer);
        SyncRes s = sync_state(c);
        const cJSON *tile = find_by_id(cJSON_GetObjectItemCaseSensitive(s.res, "controls"), "sleepTimer");
        const cJSON *offered = find_by_id(cJSON_GetObjectItemCaseSensitive(s.res, "catalog"), "sleepTimer");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(tile, "available")) == TIMER[i].there, "t27 the tile %zu", i);
        CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tile, "value")), TIMER[i].there ? "Off" : "Not Available", "t27 it says %zu", i);
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(offered, "available")) == TIMER[i].there, "t27 the gallery %zu", i);
        const cJSON *other = find_by_id(cJSON_GetObjectItemCaseSensitive(s.res, "controls"), "screenOff");
        CHECK(cJSON_IsTrue(cJSON_GetObjectItemCaseSensitive(other, "available")), "t27 the others stay %zu", i);
        cJSON_Delete(s.res);
        control_free(c);
        cJSON_Delete(mem.cfg);
        fake_tv_free(&tv);
    }
}

/* What the TV says when it's asked anew is what the state kept has already, without asking */
static void kept_is_asked(FakeTv *tv, Control *c, const char *when)
{
    int calls = tv->ncalls;
    cJSON *kept = control_last(c);
    CHECK(kept && tv->ncalls == calls, "t28 %s: there's a state, and nothing is asked", when);
    SyncRes s = sync_state(c);
    char *a = cJSON_PrintUnformatted(kept), *b = cJSON_PrintUnformatted(s.res);
    CHECK(kept && s.res && cJSON_Compare(kept, s.res, 1), "t28 %s: the state kept\n%s\n  isn't the TV's\n%s", when, a, b);
    free(a);
    free(b);
    cJSON_Delete(kept);
    cJSON_Delete(s.res);
}

static int tv_has_live_tv(void *ctx) { (void)ctx; return 1; }

static void test_28_last_state(void)
{
    static const char *const RUN[] = { "sound", "sleepTimer", "sleepTimer", "eyeComfort", "soundMode", "brightness", "energySaving",
                                       "gameOptimizer", "toneMapping", "lamp", "lamp" };
    FakeTv tv; fake_tv_init(&tv);
    tv.sdr = 0;
    MemCfg mem = { cJSON_CreateObject() };
    cJSON *list = cJSON_AddArrayToObject(mem.cfg, "controlCenter");
    static const char *const SMALL[] = { "power", "screenOff", "sleepTimer", "inputs", "pictureMode", "eyeComfort", "sound", "soundMode",
                                         "brightness", "energySaving", "gameOptimizer", "toneMapping", "lamp", "network", "settings" };
    for (size_t i = 0; i < sizeof SMALL / sizeof *SMALL; i++) {
        cJSON *it = cJSON_CreateObject();
        cJSON_AddStringToObject(it, "id", SMALL[i]);
        cJSON_AddStringToObject(it, "size", "small");
        cJSON_AddItemToArray(list, it);
    }
    LampState lamp = { 0 };
    ControlExtra extra = {
        .id = "lamp", .title = "Lamp", .kind = "switch", .icon = "ambient", .group = "Ambient Light", .sizes = { "small", NULL },
        .ctx = &lamp, .available = lamp_avail, .read = lamp_read, .run = lamp_run
    };
    Control *c = make_ctrl(&tv, &mem, &extra, 1);
    CHECK(!control_last(c), "t28 none before one was read");
    SyncRes s = sync_state(c);
    cJSON_Delete(s.res);
    kept_is_asked(&tv, c, "as read");

    /* after each control that steps or switches, and the actions the lists make */
    for (size_t i = 0; i < sizeof RUN / sizeof *RUN; i++) {
        cJSON *quick = cJSON_CreateObject();
        cJSON_AddTrueToObject(quick, "quick");
        s = sync_act(c, "run", RUN[i], quick);
        CHECK(!s.has_err, "t28 %s: %s", RUN[i], s.err);
        cJSON_Delete(quick);
        cJSON_Delete(s.res);
        kept_is_asked(&tv, c, RUN[i]);
    }
    static const struct { const char *action, *value; } ACT[] = { { "pictureMode", "vivid" }, { "sound", "tv_speaker" }, { "sleepTimer", "off" }, { "eyeComfort", "off" } };
    for (size_t i = 0; i < sizeof ACT / sizeof *ACT; i++) {
        s = sync_act(c, ACT[i].action, ACT[i].value, NULL);
        CHECK(!s.has_err, "t28 %s: %s", ACT[i].action, s.err);
        cJSON_Delete(s.res);
        kept_is_asked(&tv, c, ACT[i].action);
    }

    /* one asked for before a change, and answered after it, doesn't take the change back */
    SyncRes late = { 0 };
    tv.hold = "connectionmanager/getStatus";
    control_state(c, capture_res, &late);
    CHECK(!late.done, "t28 a state on its way");
    s = sync_act(c, "eyeComfort", "on", NULL);
    cJSON_Delete(s.res);
    let_go(&tv);
    CHECK(late.done && late.res, "t28 it comes");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(late.res, "eyeComfort")), "off", "t28 with what was so");
    cJSON_Delete(late.res);
    cJSON *kept = control_last(c);
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(kept, "eyeComfort")), "on", "t28 and the change stays");
    cJSON_Delete(kept);
    /* nor does an older one take a newer one's place */
    late = (SyncRes){ 0 };
    tv.hold = "connectionmanager/getStatus";
    control_state(c, capture_res, &late);
    tv.wifi = "Another Wi-Fi";
    s = sync_state(c);
    cJSON_Delete(s.res);
    let_go(&tv);
    cJSON_Delete(late.res);
    kept_is_asked(&tv, c, "an older one came after a newer one");

    /* an extra control run by one who doesn't show the state kept: it's read when it's next asked for */
    s = sync_act(c, "run", "lamp", NULL);
    cJSON_Delete(s.res);
    CHECK(!control_last(c), "t28 a control whose value isn't known");

    /* the controls on show change: a new one has no value yet */
    s = sync_state(c);
    cJSON_Delete(s.res);
    s = sync_act(c, "reset", NULL, NULL);
    cJSON_Delete(s.res);
    CHECK(!control_last(c), "t28 the controls on show changed");

    /* what the TV didn't say isn't kept as the last known */
    own_reply(&tv, "/getAllInputStatus", NULL, "{\"returnValue\":false,\"errorText\":\"no answer\"}");
    s = sync_state(c);
    CHECK(s.res && !control_last(c), "t28 a service that isn't up yet");
    cJSON_Delete(s.res);

    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

/* Everything is asked in one go, each thing once, and webOS's whole list of apps only when nobody knows of Live TV */
static void test_29_what_is_asked(void)
{
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_Parse("{\"controlCenter\":[{\"id\":\"brightness\",\"size\":\"small\"},{\"id\":\"soundMode\",\"size\":\"small\"}]}") };
    LunaTestHooks hooks = { .call = fake_luna_call, .hook_ctx = &tv };
    luna_set_test_hooks(&hooks);
    Control *c = control_new(&(ControlOpts){ .read_config = mem_read, .write_config = mem_write, .config_ctx = &mem, .live_tv = tv_has_live_tv });
    SyncRes late = { 0 };
    tv.hold = "connectionmanager/getStatus";
    control_state(c, capture_res, &late);
    int asked = tv.ncalls;
    CHECK(asked == 6 + 5 + 2, "t29 six for the TV, a description for each of the five settings, a value for the two on show: %d", asked);
    for (int i = 0; i < tv.ncalls; i++) {
        CHECK(!ends_with(tv.calls[i].uri, "/listApps"), "t29 the apps aren't asked for");
        for (int k = 0; k < i; k++)
            CHECK(strcmp(tv.calls[i].uri, tv.calls[k].uri) || !cJSON_Compare(tv.calls[i].params, tv.calls[k].params, 1), "t29 asked twice: %s", tv.calls[i].uri);
    }
    let_go(&tv);
    CHECK(late.done && tv.ncalls == asked, "t29 and no more once they're in");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(late.res, "inputs"), 0), "appId")),
              "com.webos.app.livetv", "t29 Live TV is listed");
    cJSON_Delete(late.res);

    /* a setting that steps: its description and its value at once, then the new one */
    int before = tv.ncalls;
    SyncRes s = sync_act(c, "run", "brightness", NULL);
    CHECK(!s.has_err && tv.ncalls == before + 3, "t29 a step: %d calls", tv.ncalls - before);
    cJSON_Delete(s.res);
    before = tv.ncalls;
    s = sync_act(c, "input", "com.webos.app.hdmi2", NULL);
    CHECK(!s.has_err && tv.ncalls == before + 2, "t29 an input: whether it's there, and its app: %d calls", tv.ncalls - before);
    cJSON_Delete(s.res);
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

static int shows_live_tv(Control *c)
{
    SyncRes s = sync_state(c);
    const cJSON *first = cJSON_GetArrayItem(cJSON_GetObjectItemCaseSensitive(s.res, "inputs"), 0);
    const char *id = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(first, "appId"));
    int shown = id && !strcmp(id, "com.webos.app.livetv");
    cJSON_Delete(s.res);
    return shown;
}

static int lookups(const FakeTv *tv)
{
    int n = 0;
    for (int i = 0; i < tv->ncalls; i++) n += ends_with(tv->calls[i].uri, "/getAppInfo");
    return n;
}

/* Live TV missing from the apps: what isn't webOS's own word on it isn't kept, nor asked for without a list of apps */
static void test_30_live_tv_not_listed(void)
{
    static const char *const NO_ANSWER[] = {
        "{\"returnValue\":false,\"errorText\":\"no answer from luna://com.webos.service.applicationmanager/getAppInfo\"}",
        "{\"returnValue\":false,\"errorCode\":-1,\"errorText\":\"com.webos.service.applicationmanager is not running.\"}",
        "{\"returnValue\":false}",
    };
    static const char *const YES = "{\"returnValue\":true,\"appInfo\":{\"id\":\"com.webos.app.livetv\"}}";
    static const char *const NO_APPS[] = { "{\"returnValue\":true,\"apps\":[]}", "{\"returnValue\":false,\"errorText\":\"no answer\"}" };
    FakeTv tv; fake_tv_init(&tv);
    MemCfg mem = { cJSON_CreateObject() };
    Control *c = make_ctrl(&tv, &mem, NULL, 0);
    own_reply(&tv, "/getAppInfo", NULL, YES);
    own_reply(&tv, "/listApps", NULL, NO_APPS[0]);
    for (int i = 0; i < 2; i++) {
        tv.own[1].json = NO_APPS[i];
        CHECK(!shows_live_tv(c) && !lookups(&tv), "t30 no list of apps (%d): not asked about", i);
    }
    tv.own[1].json = "{\"returnValue\":true,\"apps\":[{\"id\":\"netflix\"}]}";
    for (int i = 0; i < 3; i++) {
        tv.own[0].json = NO_ANSWER[i];
        CHECK(!shows_live_tv(c) && lookups(&tv) == i + 1, "t30 no answer about it: %s", NO_ANSWER[i]);
    }
    tv.own[0].json = YES;
    CHECK(shows_live_tv(c) && lookups(&tv) == 4, "t30 asked again, and there");
    CHECK(shows_live_tv(c) && lookups(&tv) == 4, "t30 and the answer is kept");
    control_free(c);
    cJSON_Delete(mem.cfg);
    fake_tv_free(&tv);
}

int main(void)
{
    char logdir[] = "/tmp/homeplus-ctrl-test-XXXXXX";
    if (mkdtemp(logdir)) {
        char lp[256];
        snprintf(lp, sizeof lp, "%s/test.log", logdir);
        log_init(lp);
    }

    Loop *loop = loop_new();
    luna_init(loop, NULL);
    lang_clear();

    test_01_panel_state();
    test_02_network_wired_and_none();
    test_03_sound_offers_arc_when_asleep();
    test_04_sound_remembers_other_outputs();
    test_05_sound_steps_and_rejects();
    test_06_sleep_timer_steps();
    test_07_sleep_timer_remain_step();
    test_08_earc_label();
    test_09_input_validation();
    test_10_power_and_screen_off();
    test_11_picture_mode();
    test_12_eye_comfort();
    test_13_default_list_and_catalog_availability();
    test_14_clean_saved_list();
    test_15_layout_save_read_reset();
    test_16_steppers_and_brightness();
    test_17_switches_and_not_available();
    test_18_on_tristate_glyphs();
    test_19_extra_controls();
    test_20_short_and_full_names();
    test_21_values_as_they_came();
    test_22_replies_of_other_types();
    test_23_brightness_from_a_string();
    test_24_behind_a_receiver();
    test_25_behind_a_receiver_left_out();
    test_26_in_a_language();
    test_27_webos_4();
    test_28_last_state();
    test_29_what_is_asked();
    test_30_live_tv_not_listed();

    luna_set_test_hooks(NULL);
    luna_shutdown();
    loop_free(loop);
    rm_rf(logdir);

    if (failures) {
        printf("control_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("control_test: ok (30 cases)\n");
    return 0;
}

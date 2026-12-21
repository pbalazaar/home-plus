/* Unit tests for service/src/control.c — all 20 cases from test/control.test.js. */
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

static int ends_with(const char *s, const char *suf)
{
    size_t sl = strlen(s), sufl = strlen(suf);
    return sl >= sufl && strcmp(s + sl - sufl, suf) == 0;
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
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return (LunaCallId)tv->ncalls;
}

typedef struct {
    int done;
    cJSON *res;
    char err[256];
    int has_err;
} SyncRes;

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
    CHECK(cJSON_GetArraySize(outs) == 2, "t3 2 outputs");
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
    CHECK(cJSON_GetArraySize(outs) == 3, "t4 3 outputs");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetArrayItem(outs, 2)), "bt_soundbar", "t4 bt_soundbar");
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
    CHECK(cJSON_GetArraySize(outs) == 3, "t4 after restart 3 outputs");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetArrayItem(outs, 2)), "bt_soundbar", "t4 after restart bt");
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
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(s.res, "soundOutput")), "external_arc", "t5 res");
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
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tv.calls[tv.ncalls - 1].params, "id")),
              "com.webos.app.hdmi2", "t9 launch id");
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
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tv.calls[tv.ncalls - 1].params, "reason")),
              "remoteKey", "t10 reason");
    cJSON_Delete(s.res);

    s = sync_act(c, "screenOff", NULL, NULL);
    CHECK(!s.has_err, "t10 screenOff ok");
    CHECK_STR(tv.calls[tv.ncalls - 1].uri, "luna://com.webos.service.tvpower/power/turnOffScreen", "t10 screen uri");
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(tv.calls[tv.ncalls - 1].params, "standbyMode")),
              "active", "t10 active");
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
    CHECK_STR(cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(cJSON_GetArrayItem(saved, 2), "id")), "settings", "t15 pinned settings");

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

    luna_set_test_hooks(NULL);
    luna_shutdown();
    loop_free(loop);
    rm_rf(logdir);

    if (failures) {
        printf("control_test: %d failure(s)\n", failures);
        return 1;
    }
    printf("control_test: ok (20 cases)\n");
    return 0;
}

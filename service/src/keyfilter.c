/* Home+'s service: its key filter in LG's compositor. See keyfilter.h. */
#include "keyfilter.h"
#include "js.h"
#include "lang.h"
#include "luna_bus.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CONFIGD_URI "luna://com.webos.service.config"
#define BEFORE_HANDLER "handleSystemKeys"
#define FILE_PREFIX "keyfilter-"

/* A change to make: what's wanted once its turn comes. cb is NULL for one that configd's own word brought. */
typedef struct Change {
    KeyFilterCb cb;
    void *ctx;
    int removing; /* its files go too */
    struct Change *next;
} Change;

struct KeyFilter {
    Loop *loop;
    const char *(*dir_fn)(void *ctx);
    const char *(*token_fn)(void *ctx);
    char *api;
    char *app_id;
    const char *(*lg_home_fn)(void *ctx);
    void (*rebuilt_fn)(const char *what, void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    void *ctx;

    cJSON *list;           /* the compositor's, as configd last said (NULL: it hasn't, or has none) */
    int has_wanted;
    int want_home, want_settings, want_input;

    char *placed_file;     /* the filter Home+ put in the list, and the keys it takes (NULL: none) */
    int placed_home, placed_settings, placed_input;

    char *failed;          /* why the last change wasn't made (NULL: it was) */
    char *mine_json;       /* the list Home+ set, until configd says it back */

    Change *changes;       /* the first is the one under way */
    int running;           /* in run_changes(), or in a change's callback: the next one waits */
    int asked;             /* configd is asked to set the list */
    LunaCallId call;
    char *next_file;       /* what the list will have then (NULL: none of Home+'s), and its keys */
    int next_home, next_settings, next_input;

    LunaSubId sub_id;
    LoopTimerId retry_timer;
    int first_msg;
};

static void kf_log(const KeyFilter *kf, const char *msg)
{
    if (kf->log_fn) kf->log_fn(msg, kf->ctx);
    else log_msg("%s", msg);
}

static int is_ours_entry(const cJSON *f)
{
    if (!cJSON_IsObject(f)) return 0;
    const char *h = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "handler"));
    return h && strcmp(h, KEYFILTER_HANDLER) == 0;
}

cJSON *keyfilter_with_filter(const cJSON *list, const char *file)
{
    if (!cJSON_IsArray(list)) return NULL;
    cJSON *lg = cJSON_CreateArray();
    if (!lg) return NULL;
    int insert_at = -1;
    int idx = 0;
    const cJSON *f;
    cJSON_ArrayForEach(f, list) {
        if (is_ours_entry(f)) continue;
        if (insert_at < 0 && cJSON_IsObject(f)) {
            const char *h = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "handler"));
            if (h && strcmp(h, BEFORE_HANDLER) == 0) insert_at = idx;
        }
        cJSON_AddItemToArray(lg, cJSON_Duplicate(f, 1));
        idx++;
    }
    if (!file) return lg;
    if (insert_at < 0) {
        cJSON_Delete(lg);
        return NULL;
    }
    cJSON *entry = cJSON_CreateObject();
    cJSON_AddStringToObject(entry, "file", file);
    cJSON_AddStringToObject(entry, "handler", KEYFILTER_HANDLER);
    cJSON_InsertItemInArray(lg, insert_at, entry);
    return lg;
}

static char *json_quote_str(const char *s)
{
    cJSON *j = cJSON_CreateString(s ? s : "");
    char *out = cJSON_PrintUnformatted(j);
    cJSON_Delete(j);
    return out;
}

/* The text is 0.31.1's to the last byte, the name of the file it was written in then included: the filter's file is named
 * for its contents, so with any other an update would change LG's list, which can bring Quick Settings up
 * (reload_guard.h). */
char *keyfilter_source(int home, int settings, int input,
                       const char *api, const char *token,
                       const char *app_id, const char *lg_home)
{
    cJSON *id_obj = cJSON_CreateObject();
    cJSON_AddStringToObject(id_obj, "id", app_id ? app_id : "");
    char *id_inner = cJSON_PrintUnformatted(id_obj);
    cJSON_Delete(id_obj);
    char *id_quoted = json_quote_str(id_inner);
    free(id_inner);

    /* LG's home screen: its app, or webOS 4.0's own calls for it (LG's handleSystemKeys: as Home is pressed, and let go) */
    char *lg_open = NULL;
    if (lg_home) {
        cJSON *lg_obj = cJSON_CreateObject();
        cJSON_AddStringToObject(lg_obj, "id", lg_home);
        char *lg_inner = cJSON_PrintUnformatted(lg_obj);
        cJSON_Delete(lg_obj);
        char *lg_quoted = json_quote_str(lg_inner);
        lg_open = lang_fmt_dup("lunaCall.send(\"com.webos.applicationManager\", \"/launch\", %s);", lg_quoted ? lg_quoted : "\"{}\"");
        free(lg_inner);
        free(lg_quoted);
    } else {
        lg_open = strdup("{ global.prepareToGoHome(); global.goHome(); }");
    }

    char *api_quoted = json_quote_str(api);
    char *tok_quoted = json_quote_str(token);

    StrBuf sb;
    sb_init(&sb);
    sb_printf(&sb,
        "// Home+'s key filter, run by LG's compositor from configd's %s. Written by\n"
        "// Home+'s service (service/keyfilter.js); a reboot, or Remove Home+, takes it out of the list.\n"
        "// Home: Home+, else LG's home screen. Settings, Input: whatever Home+'s service makes of them (the\n"
        "// Control Center, its inputs), else LG's Quick Settings and Input picker. Keys LG would ignore just\n"
        "// now (in its first-time setup, under an alert) go on to LG's own filters.\n"
        "\n"
        "var homeplusKeys = {\"home\":%s,\"settings\":%s,\"input\":%s};\n"
        "\n"
        "function init() {\n"
        "}\n"
        "\n"
        "// what LG's own filters check before they act on these keys (launchHomeApp, handleHomeKeys, handleHotkeys)\n"
        "function homeplusAllowed(key) {\n"
        "    try {\n"
        "        if (bootManager.bootFirstUse && !systemPropertyService.powerOnlyMode)\n"
        "            return false;\n"
        "        if (key === Qt.Key_Super_L)\n"
        "            return !modalAlert.visible && !settingsService.disableHome;\n"
        "    } catch (e) {\n"
        "    }\n"
        "    return true;\n"
        "}\n"
        "\n"
        "function homeplusAnswer(payload) {\n"
        "    try {\n"
        "        return typeof payload === \"string\" ? JSON.parse(payload) : (payload || {});\n"
        "    } catch (e) {\n"
        "        return {};\n"
        "    }\n"
        "}\n"
        "\n"
        "// Home+, or LG's home screen when it doesn't open (Home+ is gone)\n"
        "function homeplusHome() {\n"
        "    lunaCall.send(\"com.webos.applicationManager\", \"/launch\", %s, function (payload) {\n"
        "        if (!homeplusAnswer(payload).returnValue)\n"
        "            %s\n"
        "    });\n"
        "}\n"
        "\n"
        "// Home+'s service, or LG's own system UI (lgApp) when it doesn't answer in 2 s\n"
        "function homeplusAsk(key, lgApp) {\n"
        "    var done = false, timer = 0, xhr = null;\n"
        "    var lg = function () {\n"
        "        if (done)\n"
        "            return;\n"
        "        done = true;\n"
        "        lunaCall.send(\"com.webos.service.systemUIManager\", \"/launch\", JSON.stringify({\"appId\": lgApp}));\n"
        "    };\n"
        "    try {\n"
        "        xhr = new XMLHttpRequest();\n"
        "        xhr.onreadystatechange = function () {\n"
        "            if (xhr.readyState !== 4 || done)\n"
        "                return;\n"
        "            if (timer)\n"
        "                genericTimer.cancel(timer);\n"
        "            if (xhr.status === 200)\n"
        "                done = true;\n"
        "            else\n"
        "                lg();\n"
        "        };\n"
        "        xhr.open(\"POST\", %s);\n"
        "        xhr.setRequestHeader(\"Content-Type\", \"application/json\");\n"
        "        xhr.setRequestHeader(\"X-Homeplus-Token\", %s);\n"
        "        xhr.send(JSON.stringify({\"key\": key}));\n"
        "    } catch (e) {\n"
        "        lg();\n"
        "        return;\n"
        "    }\n"
        "    try {\n"
        "        timer = genericTimer.set(2000, function () {\n"
        "            lg();\n"
        "            try { xhr.abort(); } catch (e) {}\n"
        "        });\n"
        "    } catch (e) {\n"
        "    }\n"
        "}\n"
        "\n"
        "function %s(key, pressed, autoRepeat) {\n"
        "    var name = key === Qt.Key_Super_L ? \"home\" : key === WebOS.Key_webOS_Settings ? \"settings\"\n"
        "             : key === WebOS.Key_webOS_InputSource ? \"input\" : \"\";\n"
        "    if (!name || !homeplusKeys[name] || !homeplusAllowed(key))\n"
        "        return KeyPolicy.NextPolicy;\n"
        "    if (pressed && !autoRepeat) {\n"
        "        if (name === \"home\")\n"
        "            homeplusHome();\n"
        "        else if (name === \"settings\")\n"
        "            homeplusAsk(\"settings\", \"com.webos.app.quicksettings\");\n"
        "        else\n"
        "            homeplusAsk(\"input\", \"com.webos.app.quickinputpicker\");\n"
        "    }\n"
        "    return KeyPolicy.Accepted;\n"
        "}\n",
        KEYFILTER_CONFIG,
        home ? "true" : "false",
        settings ? "true" : "false",
        input ? "true" : "false",
        id_quoted ? id_quoted : "\"{}\"",
        lg_open ? lg_open : ";",
        api_quoted ? api_quoted : "\"\"",
        tok_quoted ? tok_quoted : "\"\"",
        KEYFILTER_HANDLER);

    free(id_quoted);
    free(lg_open);
    free(api_quoted);
    free(tok_quoted);
    return sb_take(&sb);
}

static void set_text(char **to, const char *text)
{
    char *copy = text ? strdup(text) : NULL;
    free(*to);
    *to = copy;
}

/* Its files but the one in the list (keep): those the compositor no longer runs */
static void kf_tidy(const KeyFilter *kf, const char *keep)
{
    const char *dir = kf->dir_fn ? kf->dir_fn(kf->ctx) : config_dir_path();
    DIR *d = dir && *dir ? opendir(dir) : NULL;
    if (!d) return;
    struct dirent *de;
    size_t plen = strlen(FILE_PREFIX);
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        if (n < plen + 3 || strncmp(de->d_name, FILE_PREFIX, plen) != 0 || strcmp(de->d_name + n - 3, ".js") != 0) continue;
        char *full = lang_fmt_dup("%s/%s", dir, de->d_name);
        if (full && (!keep || strcmp(full, keep) != 0)) (void)unlink(full);
        free(full);
    }
    closedir(d);
}

int keyfilter_available(const KeyFilter *kf)
{
    if (!kf || !kf->list) return 0;
    cJSON *test = keyfilter_with_filter(kf->list, "x");
    if (!test) return 0;
    cJSON_Delete(test);
    return 1;
}

int keyfilter_takes(const KeyFilter *kf, const char *key)
{
    if (!kf || !kf->placed_file || !key) return 0;
    if (!strcmp(key, "home")) return kf->placed_home;
    if (!strcmp(key, "settings")) return kf->placed_settings;
    if (!strcmp(key, "input")) return kf->placed_input;
    return 0;
}

/* The list has file (NULL: none of Home+'s) */
static void set_placed(KeyFilter *kf, const char *file, int home, int settings, int input)
{
    set_text(&kf->placed_file, file);
    kf->placed_home = home;
    kf->placed_settings = settings;
    kf->placed_input = input;
}

static void change_over(KeyFilter *kf)
{
    Change *c = kf->changes;
    kf->changes = c->next;
    if (c->removing) kf_tidy(kf, NULL);
    if (c->cb) c->cb(!kf->failed, kf->failed, c->ctx);
    free(c);
}

static void run_changes(KeyFilter *kf);

static void on_set_configs_reply(const cJSON *payload, void *arg)
{
    KeyFilter *kf = arg;
    int outer = kf->running;
    kf->running = 1;
    kf->asked = 0;
    kf->call = 0;
    if (!payload || cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(payload, "returnValue"))) {
        free(kf->mine_json);
        kf->mine_json = NULL;
        const char *why = js_str(payload, "errorText");
        set_text(&kf->failed, *why ? why : "no answer");
        char *msg = lang_fmt_dup("key filter: configd refused it: %s", kf->failed ? kf->failed : "");
        if (msg) kf_log(kf, msg);
        free(msg);
    } else {
        cJSON *now = keyfilter_with_filter(kf->list, kf->next_file); /* (the list may have changed meanwhile) */
        cJSON_Delete(kf->list);
        kf->list = now;
        set_placed(kf, kf->next_file, kf->next_home, kf->next_settings, kf->next_input);
        char msg[64];
        snprintf(msg, sizeof msg, "key filter: %s%s%s%s%s%s", kf->next_file ? "" : "off", kf->next_home ? "home" : "",
                 kf->next_home && (kf->next_settings || kf->next_input) ? ", " : "", kf->next_settings ? "settings" : "",
                 kf->next_settings && kf->next_input ? ", " : "", kf->next_input ? "input" : "");
        kf_log(kf, msg);
        kf_tidy(kf, kf->next_file);
    }
    change_over(kf);
    kf->running = outer;
    run_changes(kf);
}

/* The filter for these keys, written if it isn't there yet (its name is its contents). NULL if it can't be, and why in
 * kf->failed. */
static char *write_filter(KeyFilter *kf, int home, int settings, int input)
{
    const char *dir = kf->dir_fn ? kf->dir_fn(kf->ctx) : config_dir_path();
    const char *token = kf->token_fn ? kf->token_fn(kf->ctx) : "";
    char *text = keyfilter_source(home, settings, input, kf->api, token, kf->app_id, kf->lg_home_fn ? kf->lg_home_fn(kf->ctx) : NULL), *file = NULL;
    if (text && dir) {
        char sha[41];
        sha1_hex(text, strlen(text), sha);
        file = lang_fmt_dup("%s/" FILE_PREFIX "%.12s.js", dir, sha);
    }
    if (!file) {
        set_text(&kf->failed, "out of memory");
    } else if (access(file, F_OK) != 0 && write_file_atomic(file, text, strlen(text), 0600) < 0) {
        free(kf->failed);
        kf->failed = lang_fmt_dup("could not write %s: %s", file, strerror(errno));
        free(file);
        file = NULL;
    }
    free(text);
    if (!file) {
        char *msg = lang_fmt_dup("key filter: %s", kf->failed ? kf->failed : "");
        if (msg) kf_log(kf, msg);
        free(msg);
    }
    return file;
}

/* The first change of the queue: over by the time this returns, or once configd has answered */
static void settle(KeyFilter *kf)
{
    set_text(&kf->failed, NULL);
    if (!kf->has_wanted || !keyfilter_available(kf)) {
        change_over(kf);
        return;
    }
    int home = kf->want_home, settings = kf->want_settings, input = kf->want_input;
    char *file = NULL;
    if ((home || settings || input) && !(file = write_filter(kf, home, settings, input))) {
        change_over(kf);
        return;
    }

    const cJSON *there = NULL, *f;
    cJSON_ArrayForEach(f, kf->list) {
        if (is_ours_entry(f)) { there = f; break; }
    }
    if (there ? file && strcmp(js_str(there, "file"), file) == 0 : !file) { /* the list has it as wanted already */
        set_placed(kf, file, home, settings, input);
        kf_tidy(kf, file);
        free(file);
        change_over(kf);
        return;
    }

    cJSON *next = keyfilter_with_filter(kf->list, file);
    free(kf->mine_json);
    kf->mine_json = cJSON_PrintUnformatted(next); /* (no file: configd's own list again, LG's without Home+'s) */
    if (kf->rebuilt_fn) kf->rebuilt_fn("Home+ changed the list", kf->ctx);

    cJSON *params = cJSON_CreateObject();
    cJSON *configs = cJSON_AddObjectToObject(params, "configs");
    if (file) {
        cJSON_AddItemToObject(configs, KEYFILTER_CONFIG, next);
    } else {
        cJSON_AddNullToObject(configs, KEYFILTER_CONFIG);
        cJSON_Delete(next);
    }
    cJSON_AddTrueToObject(params, "volatile");
    free(kf->next_file);
    kf->next_file = file;
    kf->next_home = home;
    kf->next_settings = settings;
    kf->next_input = input;
    kf->asked = 1;
    LunaCallId id = luna_call_obj(CONFIGD_URI "/setConfigs", params, 0, on_set_configs_reply, kf);
    cJSON_Delete(params);
    if (!kf->asked) return; /* (answered already) */
    if (id) kf->call = id;
    else on_set_configs_reply(NULL, kf);
}

static void run_changes(KeyFilter *kf)
{
    if (kf->running) return;
    kf->running = 1;
    while (kf->changes && !kf->asked) settle(kf);
    kf->running = 0;
}

static void queue_change(KeyFilter *kf, KeyFilterCb cb, void *ctx, int removing)
{
    Change *c = calloc(1, sizeof *c), **p = &kf->changes;
    if (!c) {
        if (cb) cb(0, "out of memory", ctx);
        return;
    }
    c->cb = cb;
    c->ctx = ctx;
    c->removing = removing;
    while (*p) p = &(*p)->next;
    *p = c;
    run_changes(kf);
}

static void kf_watch(KeyFilter *kf);

static void on_kf_retry(Loop *loop, void *ctx)
{
    (void)loop;
    KeyFilter *kf = ctx;
    kf->retry_timer = 0;
    kf_watch(kf);
}

/* The list now, and whenever it changes: a configd reconfigure (its layers read again) drops volatile values, so Home+'s
 * filter is put back. A change but Home+'s own (said before it's made) is someone else's: Home Chooser's, or that. */
static void on_configd_msg(const cJSON *payload, void *ctx)
{
    KeyFilter *kf = ctx;
    const cJSON *configs = js_get(payload, "configs");
    if (!js_yes(configs) && !js_yes(js_get(payload, "missingConfigs"))) return;

    const cJSON *now = js_get(configs, KEYFILTER_CONFIG), *f;
    cJSON_Delete(kf->list);
    kf->list = cJSON_IsArray(now) ? cJSON_Duplicate(now, 1) : NULL;

    char *now_json = kf->list ? cJSON_PrintUnformatted(kf->list) : NULL;
    int echo = kf->mine_json && now_json && strcmp(now_json, kf->mine_json) == 0;
    free(now_json);
    free(kf->mine_json);
    kf->mine_json = NULL;
    if (!echo && !kf->first_msg && kf->rebuilt_fn) kf->rebuilt_fn("the list changed", kf->ctx);
    kf->first_msg = 0;

    int still = 0;
    cJSON_ArrayForEach(f, kf->list) {
        if (kf->placed_file && is_ours_entry(f) && strcmp(js_str(f, "file"), kf->placed_file) == 0) still = 1;
    }
    if (!still) set_placed(kf, NULL, 0, 0, 0);
    queue_change(kf, NULL, NULL, 0);
}

static void on_configd_cancel(void *ctx)
{
    KeyFilter *kf = ctx;
    kf->sub_id = 0;
    if (kf->loop) {
        if (kf->retry_timer) loop_timer_cancel(kf->loop, kf->retry_timer);
        kf->retry_timer = loop_timer_add(kf->loop, 3000, 0, on_kf_retry, kf);
    }
}

static void kf_watch(KeyFilter *kf)
{
    kf->first_msg = 1;
    cJSON *p = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(p, "configNames");
    cJSON_AddItemToArray(arr, cJSON_CreateString(KEYFILTER_CONFIG));
    cJSON_AddTrueToObject(p, "subscribe");
    kf->sub_id = luna_subscribe_obj(CONFIGD_URI "/getConfigs", p, on_configd_msg, on_configd_cancel, kf);
    cJSON_Delete(p);
    if (kf->sub_id == 0) {
        kf_log(kf, "key filter: configd watch failed");
        if (kf->loop) {
            if (kf->retry_timer) loop_timer_cancel(kf->loop, kf->retry_timer);
            kf->retry_timer = loop_timer_add(kf->loop, 10000, 0, on_kf_retry, kf);
        }
    }
}

KeyFilter *keyfilter_new(const KeyFilterOpts *opts)
{
    if (!opts) return NULL;
    KeyFilter *kf = calloc(1, sizeof *kf);
    if (!kf) return NULL;
    kf->loop = opts->loop;
    kf->dir_fn = opts->dir_fn;
    kf->token_fn = opts->token_fn;
    set_text(&kf->api, opts->api);
    set_text(&kf->app_id, opts->app_id);
    kf->lg_home_fn = opts->lg_home_fn;
    kf->rebuilt_fn = opts->rebuilt_fn;
    kf->log_fn = opts->log_fn;
    kf->ctx = opts->ctx;
    return kf;
}

void keyfilter_free(KeyFilter *kf)
{
    if (!kf) return;
    luna_cancel(kf->sub_id);
    luna_cancel(kf->call);
    if (kf->loop) loop_timer_cancel(kf->loop, kf->retry_timer);
    kf->running = 1; /* (nothing more is started, whatever the callbacks ask for) */
    if (kf->changes) set_text(&kf->failed, "the service is ending");
    while (kf->changes) change_over(kf);
    cJSON_Delete(kf->list);
    free(kf->mine_json);
    free(kf->failed);
    free(kf->placed_file);
    free(kf->next_file);
    free(kf->api);
    free(kf->app_id);
    free(kf);
}

void keyfilter_start(KeyFilter *kf)
{
    if (!kf) return;
    kf_watch(kf);
}

static void want_keys(KeyFilter *kf, int home, int settings, int input)
{
    kf->has_wanted = 1;
    kf->want_home = !!home;
    kf->want_settings = !!settings;
    kf->want_input = !!input;
}

void keyfilter_set(KeyFilter *kf, int home, int settings, int input,
                   KeyFilterCb cb, void *ctx)
{
    if (!kf) {
        if (cb) cb(0, "no key filter", ctx);
        return;
    }
    want_keys(kf, home, settings, input);
    queue_change(kf, cb, ctx, 0);
}

void keyfilter_remove(KeyFilter *kf, KeyFilterCb cb, void *ctx)
{
    if (!kf) {
        if (cb) cb(0, "no key filter", ctx);
        return;
    }
    want_keys(kf, 0, 0, 0);
    queue_change(kf, cb, ctx, 1);
}

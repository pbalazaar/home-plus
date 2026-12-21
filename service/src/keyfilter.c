/* Home+ native service: LG compositor JS key filter. See keyfilter.h. */
#include "keyfilter.h"
#include "luna_bus.h"
#include "util.h"

#include <dirent.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#define CONFIGD_URI "luna://com.webos.service.config"
#define BEFORE_HANDLER "handleSystemKeys"
#define FILE_PREFIX "keyfilter-"

typedef struct Waiter {
    KeyFilterCb cb;
    void *ctx;
    int tidy_all; /* set by keyfilter_remove */
    struct Waiter *next;
} Waiter;

struct KeyFilter {
    Loop *loop;
    const char *(*dir_fn)(void *ctx);
    const char *(*token_fn)(void *ctx);
    char api[256];
    char app_id[160];
    char lg_home[160];
    void (*rebuilt_fn)(const char *what, void *ctx);
    void (*log_fn)(const char *msg, void *ctx);
    void *ctx;

    cJSON *list;           /* last keyFilters array from configd */
    int has_wanted;
    int want_home, want_settings, want_input;

    int has_placed;
    char placed_file[1024];
    int placed_home, placed_settings, placed_input;

    char failed[256];
    char *mine_json;       /* serialized list we set, until configd echoes it */

    int settling;          /* setConfigs Luna call in flight */
    int need_rescan;       /* wanted or list changed while settling */
    Waiter *wait_head, *wait_tail;
    Waiter *cur_head, *cur_tail;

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
    int n = cJSON_GetArraySize(list);
    int insert_at = -1;
    int idx = 0;
    for (int i = 0; i < n; i++) {
        const cJSON *f = cJSON_GetArrayItem(list, i);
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

    cJSON *lg_obj = cJSON_CreateObject();
    cJSON_AddStringToObject(lg_obj, "id", lg_home ? lg_home : "");
    char *lg_inner = cJSON_PrintUnformatted(lg_obj);
    cJSON_Delete(lg_obj);
    char *lg_quoted = json_quote_str(lg_inner);
    free(lg_inner);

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
        "            lunaCall.send(\"com.webos.applicationManager\", \"/launch\", %s);\n"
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
        lg_quoted ? lg_quoted : "\"{}\"",
        api_quoted ? api_quoted : "\"\"",
        tok_quoted ? tok_quoted : "\"\"",
        KEYFILTER_HANDLER);

    free(id_quoted);
    free(lg_quoted);
    free(api_quoted);
    free(tok_quoted);
    return sb_take(&sb);
}

static void kf_tidy(const KeyFilter *kf, const char *keep)
{
    const char *dir = kf->dir_fn ? kf->dir_fn(kf->ctx) : config_dir_path();
    if (!dir || !*dir) return;
    DIR *d = opendir(dir);
    if (!d) return;
    struct dirent *de;
    size_t plen = strlen(FILE_PREFIX);
    while ((de = readdir(d)) != NULL) {
        size_t n = strlen(de->d_name);
        if (n <= plen + 3) continue;
        if (strncmp(de->d_name, FILE_PREFIX, plen) != 0) continue;
        if (strcmp(de->d_name + n - 3, ".js") != 0) continue;
        char full[1200];
        snprintf(full, sizeof full, "%s/%s", dir, de->d_name);
        if (!keep || strcmp(full, keep) != 0) (void)unlink(full);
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
    if (!kf || !kf->has_placed || !key) return 0;
    if (!strcmp(key, "home")) return kf->placed_home;
    if (!strcmp(key, "settings")) return kf->placed_settings;
    if (!strcmp(key, "input")) return kf->placed_input;
    return 0;
}

static void flush_waiters(KeyFilter *kf, Waiter *list)
{
    int ok = kf->failed[0] == '\0';
    const char *err = ok ? NULL : kf->failed;
    while (list) {
        Waiter *next = list->next;
        if (list->tidy_all) kf_tidy(kf, NULL);
        if (list->cb) list->cb(ok, err, list->ctx);
        free(list);
        list = next;
    }
}

static void kf_settle(KeyFilter *kf);

typedef struct {
    KeyFilter *kf;
    char file[1024];
    int has_file;
    int home, settings, input;
    cJSON *next_list;
} SettleCtx;

static void on_set_configs_reply(const cJSON *payload, void *arg)
{
    SettleCtx *sc = arg;
    KeyFilter *kf = sc->kf;
    const cJSON *rv = payload ? cJSON_GetObjectItemCaseSensitive(payload, "returnValue") : NULL;
    if (!payload || cJSON_IsFalse(rv)) {
        free(kf->mine_json);
        kf->mine_json = NULL;
        const char *et = payload ? cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(payload, "errorText")) : NULL;
        snprintf(kf->failed, sizeof kf->failed, "%s", (et && *et) ? et : "no answer");
        char msg[320];
        snprintf(msg, sizeof msg, "key filter: configd refused it: %s", kf->failed);
        kf_log(kf, msg);
        cJSON_Delete(sc->next_list);
    } else {
        kf->failed[0] = '\0';
        cJSON_Delete(kf->list);
        kf->list = sc->next_list;
        if (sc->has_file) {
            kf->has_placed = 1;
            snprintf(kf->placed_file, sizeof kf->placed_file, "%s", sc->file);
            kf->placed_home = sc->home;
            kf->placed_settings = sc->settings;
            kf->placed_input = sc->input;
            char names[64] = "";
            if (sc->home) strcat(names, "home");
            if (sc->settings) { if (names[0]) strcat(names, ", "); strcat(names, "settings"); }
            if (sc->input) { if (names[0]) strcat(names, ", "); strcat(names, "input"); }
            char msg[128];
            snprintf(msg, sizeof msg, "key filter: %s", names);
            kf_log(kf, msg);
            kf_tidy(kf, sc->file);
        } else {
            kf->has_placed = 0;
            kf->placed_file[0] = '\0';
            kf->placed_home = kf->placed_settings = kf->placed_input = 0;
            kf_log(kf, "key filter: off");
            kf_tidy(kf, NULL);
        }
    }
    free(sc);

    Waiter *done = kf->cur_head;
    kf->cur_head = kf->cur_tail = NULL;
    kf->settling = 0;

    if (kf->need_rescan || kf->wait_head) {
        /* Deliver completed batch's waiters, then settle next queued request */
        flush_waiters(kf, done);
        kf->need_rescan = 0;
        kf_settle(kf);
    } else {
        flush_waiters(kf, done);
    }
}

static void kf_settle(KeyFilter *kf)
{
    if (kf->settling) {
        kf->need_rescan = 1;
        return;
    }

    /* Promote queued waiters to current batch */
    Waiter *batch = kf->wait_head;
    kf->wait_head = kf->wait_tail = NULL;

    kf->failed[0] = '\0';
    if (!kf->has_wanted || !keyfilter_available(kf)) {
        flush_waiters(kf, batch);
        return;
    }

    int h = kf->want_home, s = kf->want_settings, inp = kf->want_input;
    char file[1024] = "";
    int has_file = 0;

    if (h || s || inp) {
        const char *dir = kf->dir_fn ? kf->dir_fn(kf->ctx) : config_dir_path();
        const char *tok = kf->token_fn ? kf->token_fn(kf->ctx) : "";
        char *text = keyfilter_source(h, s, inp, kf->api, tok, kf->app_id, kf->lg_home);
        if (!dir || !text) {
            free(text);
            snprintf(kf->failed, sizeof kf->failed, "could not write key filter");
            flush_waiters(kf, batch);
            return;
        }
        char sha[41];
        sha1_hex(text, strlen(text), sha);
        snprintf(file, sizeof file, "%s/%s%.12s.js", dir, FILE_PREFIX, sha);
        if (access(file, F_OK) != 0) {
            if (write_file_atomic(file, text, strlen(text), 0600) < 0) {
                free(text);
                snprintf(kf->failed, sizeof kf->failed, "could not write key filter");
                kf_log(kf, "key filter: write failed");
                flush_waiters(kf, batch);
                return;
            }
        }
        free(text);
        has_file = 1;
    }

    /* Check whether configd's current list already matches */
    const char *there_file = NULL;
    int n = cJSON_GetArraySize(kf->list);
    for (int i = 0; i < n; i++) {
        const cJSON *f = cJSON_GetArrayItem(kf->list, i);
        if (is_ours_entry(f)) {
            there_file = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "file"));
            break;
        }
    }
    int matches = there_file ? (has_file && strcmp(there_file, file) == 0) : !has_file;
    if (matches) {
        if (has_file) {
            kf->has_placed = 1;
            snprintf(kf->placed_file, sizeof kf->placed_file, "%s", file);
            kf->placed_home = h;
            kf->placed_settings = s;
            kf->placed_input = inp;
            kf_tidy(kf, file);
        } else {
            kf->has_placed = 0;
            kf->placed_file[0] = '\0';
            kf->placed_home = kf->placed_settings = kf->placed_input = 0;
            kf_tidy(kf, NULL);
        }
        flush_waiters(kf, batch);
        return;
    }

    cJSON *next_list = keyfilter_with_filter(kf->list, has_file ? file : NULL);
    if (!next_list) {
        flush_waiters(kf, batch);
        return;
    }
    free(kf->mine_json);
    kf->mine_json = cJSON_PrintUnformatted(next_list);
    if (kf->rebuilt_fn) kf->rebuilt_fn("Home+ changed the list", kf->ctx);

    cJSON *params = cJSON_CreateObject();
    cJSON *configs = cJSON_AddObjectToObject(params, "configs");
    if (has_file) {
        cJSON_AddItemToObject(configs, KEYFILTER_CONFIG, cJSON_Duplicate(next_list, 1));
    } else {
        cJSON_AddNullToObject(configs, KEYFILTER_CONFIG);
    }
    cJSON_AddTrueToObject(params, "volatile");

    SettleCtx *sc = calloc(1, sizeof *sc);
    if (!sc) {
        cJSON_Delete(params);
        cJSON_Delete(next_list);
        snprintf(kf->failed, sizeof kf->failed, "out of memory");
        flush_waiters(kf, batch);
        return;
    }
    sc->kf = kf;
    if (has_file) snprintf(sc->file, sizeof sc->file, "%s", file);
    sc->has_file = has_file;
    sc->home = h;
    sc->settings = s;
    sc->input = inp;
    sc->next_list = next_list;

    kf->settling = 1;
    kf->cur_head = batch;
    kf->cur_tail = NULL;
    LunaCallId cid = luna_call_obj(CONFIGD_URI "/setConfigs", params, 0, on_set_configs_reply, sc);
    cJSON_Delete(params);
    if (cid == 0) {
        on_set_configs_reply(NULL, sc);
    }
}

static void kf_watch(KeyFilter *kf);

static void on_kf_retry(Loop *loop, void *ctx)
{
    (void)loop;
    KeyFilter *kf = ctx;
    kf->retry_timer = 0;
    kf_watch(kf);
}

static void on_configd_msg(const cJSON *payload, void *ctx)
{
    KeyFilter *kf = ctx;
    if (!payload) return;
    const cJSON *configs = cJSON_GetObjectItemCaseSensitive(payload, "configs");
    const cJSON *missing = cJSON_GetObjectItemCaseSensitive(payload, "missingConfigs");
    if (!configs && !missing) return;

    const cJSON *now = configs ? cJSON_GetObjectItemCaseSensitive(configs, KEYFILTER_CONFIG) : NULL;
    cJSON_Delete(kf->list);
    kf->list = cJSON_IsArray(now) ? cJSON_Duplicate(now, 1) : NULL;

    char *now_json = kf->list ? cJSON_PrintUnformatted(kf->list) : strdup("null");
    int echo = (kf->mine_json && now_json && strcmp(now_json, kf->mine_json) == 0);
    free(now_json);
    free(kf->mine_json);
    kf->mine_json = NULL;

    if (!echo && !kf->first_msg) {
        if (kf->rebuilt_fn) kf->rebuilt_fn("the list changed", kf->ctx);
    }
    kf->first_msg = 0;

    if (kf->has_placed) {
        int still = 0;
        if (kf->list) {
            int n = cJSON_GetArraySize(kf->list);
            for (int i = 0; i < n; i++) {
                const cJSON *f = cJSON_GetArrayItem(kf->list, i);
                if (is_ours_entry(f)) {
                    const char *fn = cJSON_GetStringValue(cJSON_GetObjectItemCaseSensitive(f, "file"));
                    if (fn && strcmp(fn, kf->placed_file) == 0) { still = 1; break; }
                }
            }
        }
        if (!still) {
            kf->has_placed = 0;
            kf->placed_file[0] = '\0';
            kf->placed_home = kf->placed_settings = kf->placed_input = 0;
        }
    }
    kf_settle(kf);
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
    snprintf(kf->api, sizeof kf->api, "%s", opts->api ? opts->api : "");
    snprintf(kf->app_id, sizeof kf->app_id, "%s", opts->app_id ? opts->app_id : "");
    snprintf(kf->lg_home, sizeof kf->lg_home, "%s", opts->lg_home ? opts->lg_home : "");
    kf->rebuilt_fn = opts->rebuilt_fn;
    kf->log_fn = opts->log_fn;
    kf->ctx = opts->ctx;
    return kf;
}

void keyfilter_free(KeyFilter *kf)
{
    if (!kf) return;
    if (kf->sub_id) { luna_cancel(kf->sub_id); kf->sub_id = 0; }
    if (kf->loop && kf->retry_timer) { loop_timer_cancel(kf->loop, kf->retry_timer); kf->retry_timer = 0; }
    cJSON_Delete(kf->list);
    free(kf->mine_json);
    while (kf->wait_head) { Waiter *n = kf->wait_head->next; free(kf->wait_head); kf->wait_head = n; }
    while (kf->cur_head) { Waiter *n = kf->cur_head->next; free(kf->cur_head); kf->cur_head = n; }
    free(kf);
}

void keyfilter_start(KeyFilter *kf)
{
    if (!kf) return;
    kf_watch(kf);
}

static void enqueue_waiter(KeyFilter *kf, KeyFilterCb cb, void *ctx, int tidy_all)
{
    if (!cb && !tidy_all) return;
    Waiter *w = calloc(1, sizeof *w);
    if (!w) return;
    w->cb = cb;
    w->ctx = ctx;
    w->tidy_all = tidy_all;
    if (kf->wait_tail) kf->wait_tail->next = w;
    else kf->wait_head = w;
    kf->wait_tail = w;
}

void keyfilter_set(KeyFilter *kf, int home, int settings, int input,
                   KeyFilterCb cb, void *ctx)
{
    if (!kf) {
        if (cb) cb(0, "invalid keyfilter", ctx);
        return;
    }
    kf->has_wanted = 1;
    kf->want_home = !!home;
    kf->want_settings = !!settings;
    kf->want_input = !!input;
    enqueue_waiter(kf, cb, ctx, 0);
    kf_settle(kf);
}

void keyfilter_remove(KeyFilter *kf, KeyFilterCb cb, void *ctx)
{
    if (!kf) {
        if (cb) cb(0, "invalid keyfilter", ctx);
        return;
    }
    kf->has_wanted = 1;
    kf->want_home = 0;
    kf->want_settings = 0;
    kf->want_input = 0;
    enqueue_waiter(kf, cb, ctx, 1);
    kf_settle(kf);
}

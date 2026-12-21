/* Home+ native service: unit tests for apps.{c,h}. */
#include "apps.h"
#include "http_client.h"
#include "http_server.h"
#include "loop.h"
#include "luna_bus.h"
#include "service.h"
#include "util.h"

#include <pthread.h>
#include <signal.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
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

typedef struct {
    cJSON *list_apps_resp;
    cJSON *running_resp;
    char closed_ids[8][64];
    int nclosed;
    char last_remove_uri[128];
    char last_remove_params[256];
    int remove_fail;
    int running_waits; /* /running isn't answered until answer_running() */
    LunaCallCb running_cb;
    void *running_ctx;
} MockAppsBus;

static uint64_t next_cid = 1;

static LunaCallId mock_call(const char *uri, const char *params_json, int timeout_ms,
                            LunaCallCb cb, void *ctx, void *hook_ctx)
{
    (void)timeout_ms;
    MockAppsBus *b = hook_ctx;
    LunaCallId id = next_cid++;

    if (strcmp(uri, LUNA_APPMGR "/listApps") == 0) {
        if (cb) cb(b->list_apps_resp, ctx);
        return id;
    }
    if (strcmp(uri, LUNA_APPMGR "/running") == 0) {
        if (b->running_waits) {
            b->running_cb = cb;
            b->running_ctx = ctx;
        } else if (cb) cb(b->running_resp, ctx);
        return id;
    }
    if (strcmp(uri, LUNA_APPMGR "/closeByAppId") == 0) {
        cJSON *p = cJSON_Parse(params_json ? params_json : "{}");
        const cJSON *jid = cJSON_GetObjectItem(p, "id");
        if (cJSON_IsString(jid) && b->nclosed < 8) {
            snprintf(b->closed_ids[b->nclosed++], sizeof b->closed_ids[0], "%s", jid->valuestring);
        }
        cJSON_Delete(p);
        cJSON *ok = cJSON_Parse("{\"returnValue\":true}");
        if (cb) cb(ok, ctx);
        cJSON_Delete(ok);
        return id;
    }
    if (strcmp(uri, "luna://com.webos.appInstallService/dev/remove") == 0 ||
        strcmp(uri, LUNA_APPMGR "/removeLaunchPoint") == 0) {
        snprintf(b->last_remove_uri, sizeof b->last_remove_uri, "%s", uri);
        snprintf(b->last_remove_params, sizeof b->last_remove_params, "%s", params_json ? params_json : "");
        cJSON *r = cJSON_Parse(b->remove_fail ? "{\"returnValue\":false}" : "{\"returnValue\":true}");
        if (cb) cb(r, ctx);
        cJSON_Delete(r);
        return id;
    }
    cJSON *r = cJSON_Parse("{\"returnValue\":true}");
    if (cb) cb(r, ctx);
    cJSON_Delete(r);
    return id;
}

typedef struct {
    int done;
    int err;
    cJSON *res;
    char err_msg[256];
    int calls;
} JsonCap;

static void cap_json_cb(int err, const cJSON *result, const LangProblem *prob, void *ctx)
{
    JsonCap *c = ctx;
    c->calls++;
    c->done = 1;
    c->err = err;
    c->res = result ? cJSON_Duplicate(result, 1) : NULL;
    if (prob) {
        char *s = lang_shown(prob);
        snprintf(c->err_msg, sizeof c->err_msg, "%s", s ? s : "");
        free(s);
    }
}

static void cap_free(JsonCap *c)
{
    cJSON_Delete(c->res);
    memset(c, 0, sizeof *c);
}

static void *loop_thread_fn(void *arg)
{
    loop_run((Loop *)arg);
    return NULL;
}

static void media_http_handler(HttpReq *req, void *ctx)
{
    Apps *apps = ctx;
    const char *raw = http_req_raw_pathname(req);
    if (strncmp(raw, "/icon/", 6) == 0) {
        apps_serve_icon(apps, req, raw + 6);
        return;
    }
    if (strncmp(raw, "/art/", 5) == 0) {
        apps_serve_art(apps, req, raw + 5);
        return;
    }
    http_reply_empty(req, 404);
}

static int64_t fake_now = 1000000;
static int64_t test_clock_fn(void) { return fake_now; }

static void test_apps_all(void)
{
    puts("apps: filtering, hexColor, generic art, system settings, recents/running, close, remove, icon/art security");

    char color[8];
    apps_hex_color("#E50914", color); CHECK(strcmp(color, "#e50914") == 0, "hex #E50914");
    apps_hex_color("00A8E1", color);  CHECK(strcmp(color, "#00a8e1") == 0, "hex 00A8E1");
    apps_hex_color("#123", color);    CHECK(color[0] == '\0', "short hex rejected");
    apps_hex_color("zzzzzz", color);  CHECK(color[0] == '\0', "non-hex rejected");

    char dir_tmpl[] = "/tmp/homeplus-apps-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir) return;

    char nf_dir[256], yt_dir[256], dev_dir[256], recents_file[256], secret_file[256];
    snprintf(nf_dir, sizeof nf_dir, "%s/netflix", dir);
    snprintf(yt_dir, sizeof yt_dir, "%s/youtube", dir);
    snprintf(dev_dir, sizeof dev_dir, "%s/devapp", dir);
    snprintf(recents_file, sizeof recents_file, "%s/recents.json", dir);
    snprintf(secret_file, sizeof secret_file, "%s/secret.png", dir);
    mkdir_p(nf_dir, 0755);
    mkdir_p(yt_dir, 0755);
    mkdir_p(dev_dir, 0755);

    char p[300];
    snprintf(p, sizeof p, "%s/icon.png", nf_dir);      write_file_atomic(p, "NF_ICON", 7, 0644);
    snprintf(p, sizeof p, "%s/bg.jpg", nf_dir);        write_file_atomic(p, "NF_ART", 6, 0644);
    /* YouTube: missing declared icon -> guessIcon picks icon_large_256.png over icon_small.png */
    snprintf(p, sizeof p, "%s/icon_small.png", yt_dir);     write_file_atomic(p, "SMALL", 5, 0644);
    snprintf(p, sizeof p, "%s/icon_large_256.png", yt_dir); write_file_atomic(p, "LARGE", 5, 0644);
    /* Hostile app symlink escaping folderPath */
    write_file_atomic(secret_file, "SECRET_DATA", 11, 0600);
    snprintf(p, sizeof p, "%s/escape.png", dev_dir);
    CHECK(symlink(secret_file, p) == 0, "create escape symlink");

    /* Build mock listApps response */
    cJSON *list_resp = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(list_resp, "apps");
    {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "id", "netflix");
        cJSON_AddStringToObject(a, "title", "Netflix");
        cJSON_AddStringToObject(a, "folderPath", nf_dir);
        cJSON_AddStringToObject(a, "icon", "icon.png");
        cJSON_AddStringToObject(a, "bgImage", "bg.jpg");
        cJSON_AddStringToObject(a, "iconColor", "#E50914");
        cJSON_AddBoolToObject(a, "removable", 1);
        cJSON_AddBoolToObject(a, "systemApp", 0);
        cJSON_AddItemToArray(arr, a);
    }
    {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "id", "youtube");
        cJSON_AddStringToObject(a, "title", "YouTube");
        cJSON_AddStringToObject(a, "folderPath", yt_dir);
        cJSON_AddStringToObject(a, "icon", "missing.png");
        cJSON_AddStringToObject(a, "bgImage", "default_background.png"); /* generic: skipped */
        cJSON_AddBoolToObject(a, "removable", 1);
        cJSON_AddItemToArray(arr, a);
    }
    {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "id", "dev.app");
        cJSON_AddStringToObject(a, "title", "Dev App");
        cJSON_AddStringToObject(a, "folderPath", dev_dir);
        cJSON_AddStringToObject(a, "icon", "escape.png");
        cJSON_AddStringToObject(a, "bgImage", "splash_preview.jpg"); /* generic: skipped */
        cJSON_AddBoolToObject(a, "removable", 1);
        cJSON_AddItemToArray(arr, a);
    }
    {
        cJSON *a = cJSON_CreateObject();
        cJSON_AddStringToObject(a, "id", "my.dev.pkg");
        cJSON_AddStringToObject(a, "title", "My Dev");
        cJSON_AddStringToObject(a, "folderPath", "/media/developer/apps/usr/palm/applications/my.dev.pkg");
        cJSON_AddBoolToObject(a, "removable", 1);
        cJSON_AddItemToArray(arr, a);
    }
    /* Hidden / invisible / old / protected apps */
    {
        const char *skip_ids[] = { NATIVE_ID, OLD_ID, LG_HOME_ID, "com.atvlauncher.old" };
        for (size_t i = 0; i < 4; i++) {
            cJSON *a = cJSON_CreateObject();
            cJSON_AddStringToObject(a, "id", skip_ids[i]);
            cJSON_AddStringToObject(a, "title", skip_ids[i]);
            cJSON_AddBoolToObject(a, "removable", 1);
            cJSON_AddItemToArray(arr, a);
        }
        cJSON *invis = cJSON_CreateObject();
        cJSON_AddStringToObject(invis, "id", "hidden.app");
        cJSON_AddBoolToObject(invis, "visible", 0);
        cJSON_AddItemToArray(arr, invis);

        cJSON *hb = cJSON_CreateObject();
        cJSON_AddStringToObject(hb, "id", "org.webosbrew.hbchannel");
        cJSON_AddStringToObject(hb, "title", "Homebrew Channel");
        cJSON_AddBoolToObject(hb, "removable", 1);
        cJSON_AddItemToArray(arr, hb);

        cJSON *set1 = cJSON_CreateObject();
        cJSON_AddStringToObject(set1, "id", "com.palm.app.settings");
        cJSON_AddStringToObject(set1, "title", "Settings");
        cJSON_AddBoolToObject(set1, "systemApp", 1);
        cJSON_AddItemToArray(arr, set1);

        cJSON *set2 = cJSON_CreateObject();
        cJSON_AddStringToObject(set2, "id", "com.webos.app.picturesettings");
        cJSON_AddStringToObject(set2, "title", "Picture Settings");
        cJSON_AddBoolToObject(set2, "systemApp", 1);
        cJSON_AddItemToArray(arr, set2);
    }

    cJSON *run_resp = cJSON_Parse("{\"returnValue\":true,\"running\":[{\"id\":\"netflix\"},{\"id\":\"youtube\"},{\"id\":\"disney\"}]}");

    Loop *loop = loop_new();
    MockAppsBus bus = { .list_apps_resp = list_resp, .running_resp = run_resp };
    LunaTestHooks hooks = { .call = mock_call, .hook_ctx = &bus };
    luna_set_test_hooks(&hooks);
    util_set_clock_fn(test_clock_fn);

    Apps *apps = apps_new(loop, recents_file);
    CHECK(apps != NULL, "apps_new");

    /* apps_list filtering */
    JsonCap cap = { 0 };
    apps_list(apps, cap_json_cb, &cap);
    CHECK(cap.done && cap.err == 0 && cJSON_IsArray(cap.res), "apps_list ok");
    if (cap.res) {
        int seen_nf = 0, seen_yt = 0, seen_hb = 0, seen_hidden = 0;
        const cJSON *it = NULL;
        cJSON_ArrayForEach(it, cap.res) {
            const char *id = cJSON_GetStringValue(cJSON_GetObjectItem(it, "id"));
            if (strcmp(id, "netflix") == 0) {
                seen_nf = 1;
                CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(it, "icon")), "/icon/netflix") == 0, "nf icon url");
                CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(it, "art")), "/art/netflix") == 0, "nf art url");
                CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(it, "color")), "#e50914") == 0, "nf color");
                CHECK(cJSON_IsTrue(cJSON_GetObjectItem(it, "removable")), "nf removable");
            } else if (strcmp(id, "youtube") == 0) {
                seen_yt = 1;
                CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(it, "art")), "") == 0, "generic art filtered");
            } else if (strcmp(id, "org.webosbrew.hbchannel") == 0) {
                seen_hb = 1;
                CHECK(cJSON_IsFalse(cJSON_GetObjectItem(it, "removable")), "hbchannel not removable");
            } else if (strcmp(id, NATIVE_ID) == 0 || strcmp(id, OLD_ID) == 0 ||
                       strcmp(id, LG_HOME_ID) == 0 || strcmp(id, "hidden.app") == 0 ||
                       strncmp(id, "com.atvlauncher.", 16) == 0) {
                seen_hidden = 1;
            }
        }
        CHECK(seen_nf && seen_yt && seen_hb && !seen_hidden, "visible/hidden filter exact");
    }
    cap_free(&cap);

    /* apps_system_settings */
    apps_system_settings(apps, cap_json_cb, &cap);
    CHECK(cap.done && cap.err == 0 && cap.res, "apps_system_settings ok");
    if (cap.res) {
        cJSON *sa = cJSON_GetObjectItem(cap.res, "settings");
        CHECK(cJSON_GetArraySize(sa) == 2, "2 installed settings apps (got %d)", cJSON_GetArraySize(sa));
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(sa, 0), "label")), "All Settings") == 0, "All Settings label");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(sa, 1), "label")), "Picture") == 0, "Picture label");
    }
    cap_free(&cap);

    /* Recents + apps_running ordering + pruning stopped apps */
    fake_now = 1000; apps_note_foreground(apps, "netflix");
    fake_now = 2000; apps_note_foreground(apps, "youtube");
    fake_now = 3000; apps_note_foreground(apps, "stopped.app");

    apps_running(apps, cap_json_cb, &cap);
    CHECK(cap.done && cap.err == 0 && cap.res, "apps_running ok");
    if (cap.res) {
        cJSON *ra = cJSON_GetObjectItem(cap.res, "apps");
        CHECK(cJSON_GetArraySize(ra) == 2, "2 running recent apps (got %d)", cJSON_GetArraySize(ra));
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(ra, 0), "id")), "youtube") == 0, "youtube first");
        CHECK(strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(cJSON_GetArrayItem(ra, 1), "id")), "netflix") == 0, "netflix second");
    }
    cap_free(&cap);

    /* Verify recents persisted to disk and stopped.app pruned */
    char *saved_recents = tmp_read(recents_file, 4096, NULL);
    CHECK(saved_recents && strstr(saved_recents, "youtube") && !strstr(saved_recents, "stopped.app"),
          "recents file persisted & pruned: %s", saved_recents ? saved_recents : "");
    free(saved_recents);

    /* apps_close single & close_all */
    apps_close(apps, "youtube", 0, cap_json_cb, &cap);
    CHECK(cap.done && cap.err == 0 && bus.nclosed == 1 && strcmp(bus.closed_ids[0], "youtube") == 0, "close youtube");
    cap_free(&cap);

    apps_close(apps, NULL, 1, cap_json_cb, &cap);
    CHECK(cap.done && cap.err == 0 && bus.nclosed == 2 && strcmp(bus.closed_ids[1], "netflix") == 0, "close all closed netflix");
    cap_free(&cap);

    /* apps_remove: protected rejected, store app uses removeLaunchPoint, dev app uses dev/remove */
    apps_remove(apps, NATIVE_ID, cap_json_cb, &cap);
    CHECK(cap.done && cap.err == -1 && strstr(cap.err_msg, "can't be deleted") != NULL,
          "Home+ refused delete: %s", cap.err_msg);
    cap_free(&cap);

    apps_remove(apps, "netflix", cap_json_cb, &cap);
    CHECK(cap.done && cap.err == 0 && strcmp(bus.last_remove_uri, LUNA_APPMGR "/removeLaunchPoint") == 0 &&
          strstr(bus.last_remove_params, "netflix_default") != NULL,
          "store app removeLaunchPoint: %s %s", bus.last_remove_uri, bus.last_remove_params);
    cap_free(&cap);

    apps_remove(apps, "my.dev.pkg", cap_json_cb, &cap);
    CHECK(cap.done && cap.err == 0 && strcmp(bus.last_remove_uri, "luna://com.webos.appInstallService/dev/remove") == 0 &&
          strstr(bus.last_remove_params, "my.dev.pkg") != NULL,
          "dev app dev/remove: %s %s", bus.last_remove_uri, bus.last_remove_params);
    cap_free(&cap);

    /* Local /icon/ and /art/ HTTP serving: valid, guessIcon fallback, symlink escape blocked */
    HttpServer *srv = http_server_start(loop, "127.0.0.1", 0, media_http_handler, apps);
    int port = http_server_port(srv);
    pthread_t tid;
    pthread_create(&tid, NULL, loop_thread_fn, loop);

    {
        char url[128];
        HttpClientResp r;

        snprintf(url, sizeof url, "http://127.0.0.1:%d/icon/netflix", port);
        HttpClientReq req1 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req1, NULL, &r) == 0 && r.status == 200 && strcmp(r.body, "NF_ICON") == 0 &&
              http_resp_header(&r, "Content-Type") && strcmp(http_resp_header(&r, "Content-Type"), "image/png") == 0 &&
              http_resp_header(&r, "Cache-Control") && strcmp(http_resp_header(&r, "Cache-Control"), "max-age=604800") == 0,
              "netflix icon served");
        http_client_resp_free(&r);

        snprintf(url, sizeof url, "http://127.0.0.1:%d/art/netflix", port);
        HttpClientReq req2 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req2, NULL, &r) == 0 && r.status == 200 && strcmp(r.body, "NF_ART") == 0 &&
              strcmp(http_resp_header(&r, "Content-Type"), "image/jpeg") == 0,
              "netflix art served");
        http_client_resp_free(&r);

        snprintf(url, sizeof url, "http://127.0.0.1:%d/icon/youtube", port);
        HttpClientReq req3 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req3, NULL, &r) == 0 && r.status == 200 && strcmp(r.body, "LARGE") == 0,
              "youtube guessIcon picked large 256 icon (got %s)", r.body ? r.body : "");
        http_client_resp_free(&r);

        snprintf(url, sizeof url, "http://127.0.0.1:%d/icon/dev.app", port);
        HttpClientReq req4 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req4, NULL, &r) == 0 && r.status == 404,
              "symlink escape outside folderPath refused with 404 (got %d)", r.status);
        http_client_resp_free(&r);

        snprintf(url, sizeof url, "http://127.0.0.1:%d/icon/bad%%ZZ", port);
        HttpClientReq req5 = { .url = url, .timeout_ms = 2000 };
        CHECK(http_fetch(&req5, NULL, &r) == 0 && r.status == 404,
              "malformed encoded id returns 404 (got %d)", r.status);
        http_client_resp_free(&r);
    }

    loop_stop(loop);
    pthread_join(tid, NULL);
    http_server_stop(srv);
    apps_free(apps);
    util_set_clock_fn(NULL);
    luna_set_test_hooks(NULL);
    loop_free(loop);
    cJSON_Delete(list_resp);
    cJSON_Delete(run_resp);
    rm_rf(dir);
}

static cJSON *app_of(const char *id, const char *folder, const char *icon)
{
    cJSON *a = cJSON_CreateObject();
    cJSON_AddStringToObject(a, "id", id);
    cJSON_AddStringToObject(a, "title", id);
    cJSON_AddStringToObject(a, "folderPath", folder);
    cJSON_AddStringToObject(a, "icon", icon);
    cJSON_AddBoolToObject(a, "removable", 1);
    return a;
}

static const char *found_file;
static void on_found(const char *file, void *ctx)
{
    (void)ctx;
    free((char *)found_file);
    found_file = file ? strdup(file) : NULL;
}

static void test_apps_more(void)
{
    puts("apps: an app list that fails, the order of recents, icons at the edges");
    char dir_tmpl[] = "/tmp/homeplus-apps2-XXXXXX";
    char *dir = mkdtemp(dir_tmpl);
    CHECK(dir != NULL, "mkdtemp");
    if (!dir) return;
    char app_dir[256], file[300], recents_file[256];
    snprintf(app_dir, sizeof app_dir, "%s/app", dir);
    snprintf(recents_file, sizeof recents_file, "%s/recents.json", dir);
    mkdir_p(app_dir, 0755);
    snprintf(file, sizeof file, "%s/.png", app_dir);        write_file_atomic(file, "DOT", 3, 0644);
    snprintf(file, sizeof file, "%s/b_icon.png", app_dir);  write_file_atomic(file, "B", 1, 0644);
    snprintf(file, sizeof file, "%s/a_icon.png", app_dir);  write_file_atomic(file, "A", 1, 0644);
    char in_root[300];
    snprintf(in_root, sizeof in_root, "%s/b_icon.png", app_dir);

    cJSON *list = cJSON_CreateObject();
    cJSON *arr = cJSON_AddArrayToObject(list, "apps");
    cJSON_AddItemToArray(arr, app_of("guess.app", app_dir, ".png")); /* (a name, not a .png file) */
    cJSON_AddItemToArray(arr, app_of("root.app", "/", in_root));
    cJSON *sys = app_of("sys.app", app_dir, "none.png");
    cJSON_AddObjectToObject(sys, "systemApp");
    cJSON_AddItemToArray(arr, sys);

    cJSON *fails = cJSON_Parse("{\"returnValue\":false,\"errorText\":\"busy\"}");
    cJSON *runs = cJSON_Parse("{\"returnValue\":true,\"running\":[]}");

    Loop *loop = loop_new();
    MockAppsBus bus = { .list_apps_resp = fails, .running_resp = runs, .running_waits = 1 };
    LunaTestHooks hooks = { .call = mock_call, .hook_ctx = &bus };
    luna_set_test_hooks(&hooks);
    Apps *apps = apps_new(loop, recents_file);

    /* the list's failure is the answer at once, and the answer once */
    JsonCap cap = { 0 };
    apps_running(apps, cap_json_cb, &cap);
    CHECK(cap.done && cap.err == -1 && strcmp(cap.err_msg, "the TV didn't list its apps: busy") == 0,
          "answered before /running: %s", cap.err_msg);
    CHECK(bus.running_cb != NULL, "/running asked");
    if (bus.running_cb) bus.running_cb(runs, bus.running_ctx);
    CHECK(cap.calls == 1, "answered once (got %d)", cap.calls);
    cap_free(&cap);

    bus.list_apps_resp = list;
    bus.running_waits = 0;
    apps_list(apps, cap_json_cb, &cap);
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, cap.res) {
        if (!strcmp(cJSON_GetStringValue(cJSON_GetObjectItem(it, "id")), "sys.app"))
            CHECK(cJSON_IsFalse(cJSON_GetObjectItem(it, "removable")), "a systemApp of any truthy kind stays");
    }
    cap_free(&cap);

    apps_image_file(apps, APPS_IMG_ICON, "guess.app", on_found, NULL);
    CHECK(found_file && strstr(found_file, "/a_icon.png"), "the first by name of the likely ones: %s", found_file ? found_file : "-");
    apps_image_file(apps, APPS_IMG_ICON, "root.app", on_found, NULL);
    CHECK(!found_file, "nothing is inside an app at /: %s", found_file ? found_file : "-");

    apps_note_foreground(apps, "b.app");
    apps_note_foreground(apps, "a.app");
    apps_note_foreground(apps, "c.app");
    apps_note_foreground(apps, "b.app");
    apps_forget_recent(apps, "a.app");
    char *saved = tmp_read(recents_file, 4096, NULL);
    const char *b = saved ? strstr(saved, "b.app") : NULL, *c = saved ? strstr(saved, "c.app") : NULL;
    CHECK(b && c && b < c && !strstr(saved, "a.app"), "kept in the order first seen: %s", saved ? saved : "");
    free(saved);

    apps_free(apps);
    luna_set_test_hooks(NULL);
    loop_free(loop);
    cJSON_Delete(list);
    cJSON_Delete(fails);
    cJSON_Delete(runs);
    free((char *)found_file);
    found_file = NULL;
    rm_rf(dir);
}

int main(void)
{
    signal(SIGPIPE, SIG_IGN);
    test_apps_all();
    test_apps_more();
    printf(failures ? "apps_test: %d failed\n" : "apps_test: all passed\n", failures);
    return failures ? 1 : 0;
}

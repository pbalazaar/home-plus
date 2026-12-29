/* The language Home+'s texts are in (lang.c has the texts): the one picked in Settings (`language` in config.json: the
 * tag of a file in the app's assets/locales, or "en"), else the one the TV's menu language gives ("auto", or nothing
 * there), where a native speaker has checked it; else English. Its tag is written beside the token, as the token is
 * and when it is: the launcher reads it before it makes its first text (lang.c there: lang_start), which is before
 * it can ask. HOMEPLUS_LOCALES_DIR: the files are elsewhere. */
#include "state.h"

#include "js.h"
#include "luna_bus.h"
#include "service.h"
#include "util.h"

#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

static char tv[64];        /* the TV's menu language as it says it ("de-DE"): "" until it has */
static char said[64];      /* the pick the log last said has no file */
static int refused;        /* the TV wouldn't say: said once */

static const char *locales_dir(void)
{
    static char dir[1100];
    const char *elsewhere = env_str("HOMEPLUS_LOCALES_DIR", NULL);
    snprintf(dir, sizeof dir, elsewhere ? "%s" : "%s/assets/locales", elsewhere ? elsewhere : S.app_dir);
    return dir;
}

/* Whether a file is that text already, as it was left here: the launcher's start asks for them each time, and needn't
 * wait for the TV's disk */
static int is_already(const char *file, const void *data, size_t len)
{
    int fd = open(file, O_RDONLY | O_NOFOLLOW | O_NONBLOCK | O_CLOEXEC);
    if (fd < 0) return 0;
    struct stat st = { 0 };
    char has[512];
    int same = fstat(fd, &st) == 0 && S_ISREG(st.st_mode) && st.st_uid == geteuid() && (st.st_mode & 0777) == 0644 &&
               st.st_size == (off_t)len && len <= sizeof has && read(fd, has, len) == (ssize_t)len && !memcmp(has, data, len);
    close(fd);
    return same;
}

/* A file the launcher reads, in its folder (stand_in: where the preview and the tests have it instead). Written beside
 * it, then renamed over it: a link put in its place is replaced, never followed. It's made again at each start, so it
 * needn't outlast a power cut. */
int launcher_file_data(const char *name, const char *stand_in, const void *data, size_t len)
{
    char installed[1200];
    snprintf(installed, sizeof installed, "%s/%s", S.installed, name);
    const char *files[] = { installed, stand_in };
    int there = 0;
    for (int i = 0; i < 2; i++) {
        if (files[i] && *files[i]) there |= is_already(files[i], data, len) || write_file_nofollow(files[i], data, len, 0644) == 0;
    }
    return there;
}

int launcher_file(const char *name, const char *stand_in, const char *text)
{
    return launcher_file_data(name, stand_in, text, strlen(text));
}

int token_write(void)
{
    return launcher_file("api-token", env_str("HOMEPLUS_TOKEN_FILE", NULL), S.token);
}

void language_write(void)
{
    launcher_file("language", env_str("HOMEPLUS_LANGUAGE_FILE", NULL), lang_tag());
}

/* What's picked in Settings: a tag, or "auto"; the caller frees it */
static char *picked(const cJSON *cfg)
{
    const char *tag = js_str(cfg, "language");
    return strdup(*tag ? tag : "auto");
}

static int listed(const LangInfo *list, int n, const char *tag)
{
    for (int i = 0; i < n; i++) {
        if (!strcmp(list[i].tag, tag)) return 1;
    }
    return 0;
}

/* Uses the language that's due now, and writes it for the launcher. 1 if it's another than before. */
static int use_due(void)
{
    char before[16], wanted[16];
    snprintf(before, sizeof before, "%s", lang_tag());
    cJSON *cfg = config_read();
    char *pick = picked(cfg);
    LangInfo *list = NULL;
    int n = 0;
    lang_list_for(locales_dir(), pick, tv, &list, &n); /* (reading every language's file holds the start up) */
    snprintf(wanted, sizeof wanted, "%s", lang_choose(pick, tv, list, n));
    free(list);
    if (strcmp(pick, "auto") && strcmp(pick, wanted) && strcmp(pick, said)) {
        snprintf(said, sizeof said, "%s", pick);
        log_msg("language %s has no file that can be used: %s", pick, strcmp(wanted, "en") ? wanted : "English");
    }
    if (strcmp(wanted, before)) lang_use(wanted, locales_dir());
    language_write();
    free(pick);
    cJSON_Delete(cfg);
    return strcmp(lang_tag(), before) != 0;
}

void language_use(void)
{
    use_due();
}

/* Another language than before: TMDB's titles are asked for again, and the launcher is told, which then asks again for
 * all it shows (an event it misses is made up when it next asks for its data: /api/language). */
static void changed(void)
{
    log_msg("Home+ is in %s now", lang_tag());
    tmdb_forget(S.tmdb);
    emit("language");
}

void language_person(void)
{
    if (use_due()) changed();
}

cJSON *language_state(void)
{
    cJSON *cfg = config_read(), *o = cJSON_CreateObject();
    LangInfo *list = NULL;
    int n = 0;
    lang_list(locales_dir(), &list, &n);
    char *pick = picked(cfg);
    const char *choice = listed(list, n, pick) ? pick : "auto";
    cJSON_AddStringToObject(o, "language", lang_tag());
    cJSON_AddStringToObject(o, "choice", choice);
    cJSON_AddStringToObject(o, "tv", tv);
    cJSON *languages = cJSON_AddArrayToObject(o, "languages");
    for (int i = 0; i < n; i++) {
        cJSON *l = cJSON_CreateObject();
        cJSON_AddStringToObject(l, "tag", list[i].tag);
        cJSON_AddStringToObject(l, "name", list[i].name);
        cJSON_AddStringToObject(l, "status", list[i].status);
        cJSON_AddItemToArray(languages, l);
    }
    const LangInfo *offer = lang_offer(choice, tv, list, n, js_yes(js_get(cfg, "languageOffered")));
    if (offer) { /* (a draft in the TV's language, not offered yet) */
        cJSON *of = cJSON_AddObjectToObject(o, "offer");
        cJSON_AddStringToObject(of, "tag", offer->tag);
        cJSON_AddStringToObject(of, "name", offer->name);
    }
    free(pick);
    free(list);
    cJSON_Delete(cfg);
    return o;
}

/* {"language": "auto"}, or the tag of one of those languages: picked; {"offered": true} alone declines the one-time
 * offer. */
LangProblem *language_set(const cJSON *b)
{
    int offered = cJSON_IsTrue(js_get(b, "offered"));
    const cJSON *want = js_get(b, "language");
    const char *pick = cJSON_GetStringValue(want);
    if (!(offered && !want)) {
        LangInfo *list = NULL;
        int n = 0;
        lang_list(locales_dir(), &list, &n);
        int ok = pick && (!strcmp(pick, "auto") || listed(list, n, pick));
        free(list);
        if (!ok) return problem_raw("no such language");
    }
    cJSON *cfg = config_read();
    if (pick) js_set(cfg, "language", cJSON_CreateString(pick));
    if (offered || (pick && strcmp(pick, "auto"))) js_set(cfg, "languageOffered", cJSON_CreateTrue());
    LangProblem *err = config_save(cfg);
    cJSON_Delete(cfg);
    if (!err && pick && use_due()) changed();
    return err;
}

/* ------------------------------------------------------------------ the TV's own */

static void on_again(Loop *loop, void *ctx)
{
    language_watch();
}

/* Whether language_state() has an offer now */
static int offer_due(void)
{
    cJSON *cfg = config_read();
    char *pick = picked(cfg);
    LangInfo *list = NULL;
    int n = 0;
    lang_list_for(locales_dir(), pick, tv, &list, &n);
    int due = lang_offer(listed(list, n, pick) ? pick : "auto", tv, list, n, js_yes(js_get(cfg, "languageOffered"))) != NULL;
    free(list);
    free(pick);
    cJSON_Delete(cfg);
    return due;
}

/* A TV that doesn't say leaves Automatic at English */
static void on_locale(const cJSON *p, void *ctx)
{
    (void)ctx;
    if (home_is_uninstalling(S.home)) return;
    const char *ui = js_str(js_get(js_get(js_get(p, "settings"), "localeInfo"), "locales"), "UI");
    if (!*ui) {
        if (!cJSON_IsFalse(js_get(p, "returnValue"))) return;
        const char *why = js_str(p, "errorText");
        if (!refused) log_msg("the TV didn't say which language it's in: %s", *why ? why : "no reason given");
        refused = 1;
        return;
    }
    if (!strcmp(ui, tv) || strlen(ui) >= sizeof tv) return;
    snprintf(tv, sizeof tv, "%s", ui);
    log_msg("the TV is in %s", ui);
    apps_again(S.apps); /* (webOS gives its apps' names in its language) */
    if (use_due()) {
        changed();
        return;
    }
    if (offer_due()) emit("language");
}

static void on_locale_ended(void *ctx)
{
    (void)ctx;
    if (home_is_uninstalling(S.home)) return;
    log_msg("the TV's language: subscription cancelled; retrying");
    loop_timer_add(S.loop, 3000, 0, on_again, NULL);
}

void language_watch(void)
{
    if (home_is_uninstalling(S.home)) return;
    if (!luna_subscribe("luna://com.webos.settingsservice/getSystemSettings", "{\"keys\":[\"localeInfo\"],\"subscribe\":true}",
                        on_locale, on_locale_ended, NULL)) {
        log_msg("the TV's language: watch failed");
        loop_timer_add(S.loop, 10000, 0, on_again, NULL);
    }
}

/* Home+ native service: app indexing, recents, running, close/delete, local icons/art. */
#include "apps.h"
#include "control.h"
#include "js.h"
#include "luna_bus.h"
#include "service.h"
#include "util.h"

#include <ctype.h>
#include <dirent.h>
#include <limits.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <strings.h>
#include <sys/stat.h>

#define MAX_LOCAL_IMAGE_BYTES (16 * 1024 * 1024)
#define MAX_RECENTS_BYTES     (256 * 1024)
#define LISTED_MS             10000 /* how long webOS's list of apps is good for */
#define ICON_CANDIDATES       5

typedef struct {
    char *id;
    char *title;
    char *folder;
    char *icons[ICON_CANDIDATES];
    int nicons;
    char *art;
} AppEntry;

typedef struct {
    char *id;
    int64_t at;
} RecentEntry;

typedef struct Want {
    struct Want *next;
    void (*cb)(const char *why, void *ctx); /* why: NULL, or why there's no list */
    void *ctx;
} Want;

struct Apps {
    Loop *loop;
    Inputs *inputs;
    char recents_file[1024];
    int logged_sample;

    AppEntry *entries;
    size_t nentries;

    cJSON *listed;     /* those to show, as the launcher has them */
    int64_t listed_at; /* when webOS said so, monotonic; 0: it's to be asked again */
    int64_t asked_at;
    LunaCallId asking;
    Want *wants;       /* who waits for it */

    RecentEntry *recents;
    size_t nrecents;
    size_t recents_cap;
};

static const char *const HIDDEN_APPS[] = {
    NATIVE_ID,
    PANEL_ID,
    OLD_ID,
    LG_HOME_ID,
    "com.webos.app.fullhome", /* (LG's other home: webOS 4.5's and 5's) */
    "com.webos.app.homeconnect",
    "com.webos.app.voice"
};

static const char *const KEEP_APPS[] = {
    "org.webosbrew.hbchannel",
    "org.webosbrew.inputhook",
    NATIVE_ID
};

static const struct {
    const char *id;
    const char *label;
} SETTINGS_APPS[] = {
    { "com.palm.app.settings",         tn("All Settings") },
    { "com.webos.app.quicksettings",   tn("Quick Settings") },
    { "com.webos.app.picturesettings", tn("Picture") },
    { "com.webos.app.soundsettings",   tn("Sound") },
    { "com.webos.app.inputmgr",        tn("Input Manager") }
};

/* ------------------------------------------------------------------ pure helpers */

static int str_in_list(const char *s, const char *const *list, size_t n)
{
    if (!s) return 0;
    for (size_t i = 0; i < n; i++) {
        if (strcmp(s, list[i]) == 0) return 1;
    }
    return 0;
}

static int is_hidden_app(const char *id)
{
    if (!id || !id[0]) return 1;
    if (str_in_list(id, HIDDEN_APPS, sizeof HIDDEN_APPS / sizeof HIDDEN_APPS[0])) return 1;
    return strncmp(id, "com.atvlauncher.", 16) == 0;
}

static int is_deletable_app(const cJSON *a)
{
    if (!cJSON_IsObject(a)) return 0;
    const cJSON *rem = cJSON_GetObjectItemCaseSensitive(a, "removable");
    if (!cJSON_IsTrue(rem)) return 0;
    if (js_yes(js_get(a, "systemApp"))) return 0;
    const cJSON *id = cJSON_GetObjectItemCaseSensitive(a, "id");
    if (!cJSON_IsString(id)) return 0;
    return !str_in_list(id->valuestring, KEEP_APPS, sizeof KEEP_APPS / sizeof KEEP_APPS[0]);
}

void apps_hex_color(const char *in, char out[8])
{
    out[0] = '\0';
    if (!in || !in[0]) return;
    if (*in == '#') in++;
    if (strlen(in) != 6) return;
    out[0] = '#';
    for (int i = 0; i < 6; i++) {
        unsigned char c = (unsigned char)in[i];
        if (!isxdigit(c)) {
            out[0] = '\0';
            return;
        }
        out[i + 1] = (char)tolower(c);
    }
    out[7] = '\0';
}

const char *apps_mime_for_path(const char *path)
{
    if (!path) return NULL;
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    const char *dot = strrchr(base, '.');
    if (!dot || dot == base) return NULL; /* ".png" alone is a name, not an extension */
    if (strcasecmp(dot, ".png") == 0) return "image/png";
    if (strcasecmp(dot, ".jpg") == 0 || strcasecmp(dot, ".jpeg") == 0) return "image/jpeg";
    if (strcasecmp(dot, ".webp") == 0) return "image/webp";
    if (strcasecmp(dot, ".gif") == 0) return "image/gif";
    if (strcasecmp(dot, ".svg") == 0) return "image/svg+xml";
    return NULL;
}

static int ends_with_ci(const char *s, const char *suf)
{
    size_t sl = strlen(s), fl = strlen(suf);
    return sl >= fl && strcasecmp(s + sl - fl, suf) == 0;
}

/* Matches /default_background|_preview\.(png|jpe?g)$/i on basename. */
static int is_generic_art(const char *path)
{
    if (!path) return 1;
    const char *slash = strrchr(path, '/');
    const char *base = slash ? slash + 1 : path;
    if (contains_ci(base, "default_background")) return 1;
    if (ends_with_ci(base, "_preview.png") ||
        ends_with_ci(base, "_preview.jpg") ||
        ends_with_ci(base, "_preview.jpeg")) {
        return 1;
    }
    return 0;
}

static char *resolve_app_path(const char *p, const char *folder)
{
    if (!p || !p[0]) return NULL;
    if (p[0] == '/') return strdup(p);
    const char *f = (folder && folder[0]) ? folder : "/";
    size_t fl = strlen(f), pl = strlen(p);
    int need_slash = (fl > 0 && f[fl - 1] != '/');
    char *out = malloc(fl + (size_t)need_slash + pl + 1);
    if (!out) return NULL;
    memcpy(out, f, fl);
    if (need_slash) out[fl] = '/';
    memcpy(out + fl + need_slash, p, pl + 1);
    return out;
}

/* Verifies realpath(file) is strictly inside realpath(folder), has an allowed image MIME,
 * and is a regular file. Writes resolved path into out (cap >= PATH_MAX). Returns 1 ok, 0 no. */
static int inside_app(const char *file, const char *folder, char *out, size_t cap)
{
    if (!file || !file[0] || !folder || !folder[0]) return 0;
    char real_file[PATH_MAX];
    char real_dir[PATH_MAX];
    if (!realpath(file, real_file) || !realpath(folder, real_dir)) return 0;

    size_t dlen = strlen(real_dir);
    /* (an app whose folder is "/" has nothing inside it: "//" begins no path) */
    if (strncmp(real_file, real_dir, dlen) != 0 || real_file[dlen] != '/') return 0;
    if (!apps_mime_for_path(real_file)) return 0;

    struct stat st;
    if (stat(real_file, &st) != 0 || !S_ISREG(st.st_mode)) return 0;
    if (strlen(real_file) >= cap) return 0;
    memcpy(out, real_file, strlen(real_file) + 1);
    return 1;
}

static int is_guess_icon_name(const char *name)
{
    if (!name || !contains_ci(name, "icon")) return 0;
    return ends_with_ci(name, ".png") || ends_with_ci(name, ".jpg") ||
           ends_with_ci(name, ".jpeg") || ends_with_ci(name, ".webp");
}

static int guess_icon_priority(const char *name)
{
    return contains_ci(name, "large") || contains_ci(name, "big") ||
           contains_ci(name, "130") || contains_ci(name, "256") ||
           contains_ci(name, "512");
}

/* the likelier names first, each kind by name (as Node lists a folder) */
static int cmp_guess_icon(const void *a, const void *b)
{
    const char *sa = *(const char *const *)a;
    const char *sb = *(const char *const *)b;
    int by_priority = guess_icon_priority(sb) - guess_icon_priority(sa);
    return by_priority ? by_priority : strcmp(sa, sb);
}

static int guess_icon(const char *folder, char *out, size_t cap)
{
    if (!folder || !folder[0]) return 0;
    DIR *d = opendir(folder);
    if (!d) return 0;

    char **names = NULL;
    size_t n = 0, cap_n = 0;
    struct dirent *de;
    while ((de = readdir(d)) != NULL) {
        if (!is_guess_icon_name(de->d_name)) continue;
        if (n == cap_n) {
            size_t nc = cap_n ? cap_n * 2 : 8;
            char **nn = realloc(names, nc * sizeof *nn);
            if (!nn) break;
            names = nn;
            cap_n = nc;
        }
        names[n] = strdup(de->d_name);
        if (names[n]) n++;
    }
    closedir(d);

    int ok = 0;
    if (n > 0) {
        stable_sort(names, n, sizeof *names, cmp_guess_icon);
        char *cand = resolve_app_path(names[0], folder);
        if (cand) {
            ok = inside_app(cand, folder, out, cap);
            free(cand);
        }
    }
    for (size_t i = 0; i < n; i++) free(names[i]);
    free(names);
    return ok;
}

/* ------------------------------------------------------------------ index & recents */

static void free_entries(AppEntry *entries, size_t n)
{
    for (size_t i = 0; i < n; i++) {
        free(entries[i].id);
        free(entries[i].title);
        free(entries[i].folder);
        for (int k = 0; k < entries[i].nicons; k++) free(entries[i].icons[k]);
        free(entries[i].art);
    }
    free(entries);
}

static const AppEntry *find_entry(const Apps *apps, const char *id)
{
    if (!apps || !id) return NULL;
    for (size_t i = 0; i < apps->nentries; i++) {
        if (strcmp(apps->entries[i].id, id) == 0) return &apps->entries[i];
    }
    return NULL;
}

static void load_recents(Apps *apps)
{
    size_t len = 0;
    char *raw = tmp_read(apps->recents_file, MAX_RECENTS_BYTES, &len);
    if (!raw) return;
    cJSON *j = cJSON_ParseWithLength(raw, len);
    free(raw);
    if (!cJSON_IsObject(j)) {
        cJSON_Delete(j);
        return;
    }
    const cJSON *it = NULL;
    cJSON_ArrayForEach(it, j) {
        if (!it->string || !cJSON_IsNumber(it)) continue;
        if (apps->nrecents == apps->recents_cap) {
            size_t nc = apps->recents_cap ? apps->recents_cap * 2 : 16;
            RecentEntry *nr = realloc(apps->recents, nc * sizeof *nr);
            if (!nr) break;
            apps->recents = nr;
            apps->recents_cap = nc;
        }
        char *dup = strdup(it->string);
        if (!dup) break;
        apps->recents[apps->nrecents].id = dup;
        apps->recents[apps->nrecents].at = js_to_int64(it->valuedouble);
        apps->nrecents++;
    }
    cJSON_Delete(j);
}

static void save_recents(const Apps *apps)
{
    cJSON *o = cJSON_CreateObject();
    if (!o) return;
    for (size_t i = 0; i < apps->nrecents; i++) {
        cJSON_AddNumberToObject(o, apps->recents[i].id, (double)apps->recents[i].at);
    }
    char *s = cJSON_PrintUnformatted(o);
    cJSON_Delete(o);
    if (!s) return;
    (void)tmp_write(apps->recents_file, s, strlen(s));
    free(s);
}

static int64_t recent_at(const Apps *apps, const char *id, int *found)
{
    for (size_t i = 0; i < apps->nrecents; i++) {
        if (strcmp(apps->recents[i].id, id) == 0) {
            if (found) *found = 1;
            return apps->recents[i].at;
        }
    }
    if (found) *found = 0;
    return 0;
}

static void recent_remove_at(Apps *apps, size_t i)
{
    free(apps->recents[i].id);
    memmove(&apps->recents[i], &apps->recents[i + 1], (apps->nrecents - i - 1) * sizeof *apps->recents);
    apps->nrecents--;
}

static void recent_delete_nosave(Apps *apps, const char *id)
{
    for (size_t i = 0; i < apps->nrecents; i++) {
        if (strcmp(apps->recents[i].id, id) == 0) {
            recent_remove_at(apps, i);
            return;
        }
    }
}

Apps *apps_new(Loop *loop, const char *recents_file, Inputs *inputs)
{
    Apps *apps = calloc(1, sizeof *apps);
    if (!apps) return NULL;
    apps->loop = loop;
    apps->inputs = inputs;
    const char *rf = (recents_file && recents_file[0])
        ? recents_file
        : env_str("HOMEPLUS_RECENTS_FILE", "/tmp/homeplus-recents.json");
    snprintf(apps->recents_file, sizeof apps->recents_file, "%s", rf);
    load_recents(apps);
    return apps;
}

void apps_free(Apps *apps)
{
    if (!apps) return;
    if (apps->asking) luna_cancel(apps->asking);
    while (apps->wants) {
        Want *w = apps->wants;
        apps->wants = w->next;
        w->cb("cancelled", w->ctx);
        free(w);
    }
    cJSON_Delete(apps->listed);
    free_entries(apps->entries, apps->nentries);
    for (size_t i = 0; i < apps->nrecents; i++) free(apps->recents[i].id);
    free(apps->recents);
    free(apps);
}

void apps_note_foreground(Apps *apps, const char *app_id)
{
    if (!apps || !app_id || !app_id[0]) return;
    int64_t now = clock_now_ms();
    for (size_t i = 0; i < apps->nrecents; i++) {
        if (strcmp(apps->recents[i].id, app_id) == 0) {
            apps->recents[i].at = now;
            save_recents(apps);
            return;
        }
    }
    if (apps->nrecents == apps->recents_cap) {
        size_t nc = apps->recents_cap ? apps->recents_cap * 2 : 16;
        RecentEntry *nr = realloc(apps->recents, nc * sizeof *nr);
        if (!nr) return;
        apps->recents = nr;
        apps->recents_cap = nc;
    }
    char *dup = strdup(app_id);
    if (!dup) return;
    apps->recents[apps->nrecents].id = dup;
    apps->recents[apps->nrecents].at = now;
    apps->nrecents++;
    save_recents(apps);
}

void apps_forget_recent(Apps *apps, const char *app_id)
{
    if (!apps || !app_id || !app_id[0]) return;
    recent_delete_nosave(apps, app_id);
    save_recents(apps);
}

static void log_sample(const cJSON *apps_arr, int count)
{
    static const char *const FIELDS[] = { "id", "folderPath", "icon", "largeIcon", "mediumIcon", "bgImage" };
    cJSON *sample = cJSON_CreateArray();
    const cJSON *a = apps_arr->child;
    for (int i = 0; a && i < 3; i++, a = a->next) {
        cJSON *o = cJSON_CreateObject();
        for (size_t k = 0; k < sizeof FIELDS / sizeof FIELDS[0]; k++) {
            const cJSON *v = js_get(a, FIELDS[k]);
            if (v) cJSON_AddItemToObject(o, FIELDS[k], cJSON_Duplicate(v, 1));
        }
        cJSON_AddItemToArray(sample, o);
    }
    char *s = cJSON_PrintUnformatted(sample);
    cJSON_Delete(sample);
    log_msg("listApps %d apps; sample: %s", count, s ? s : "[]");
    free(s);
}

void apps_index_json(Apps *apps, const cJSON *apps_arr)
{
    if (!apps || !cJSON_IsArray(apps_arr)) return;
    int count = cJSON_GetArraySize(apps_arr);
    if (!apps->logged_sample && count > 0) {
        apps->logged_sample = 1;
        log_sample(apps_arr, count);
    }

    AppEntry *next = count > 0 ? calloc((size_t)count, sizeof *next) : NULL;
    size_t n = 0;
    const cJSON *a = NULL;
    cJSON_ArrayForEach(a, apps_arr) {
        if (!cJSON_IsObject(a) || !next) continue;
        const cJSON *jid = cJSON_GetObjectItemCaseSensitive(a, "id");
        if (!cJSON_IsString(jid) || !jid->valuestring[0]) continue;
        const cJSON *jtitle = cJSON_GetObjectItemCaseSensitive(a, "title");
        const cJSON *jfolder = cJSON_GetObjectItemCaseSensitive(a, "folderPath");
        const char *folder = cJSON_IsString(jfolder) ? jfolder->valuestring : "";

        AppEntry *e = &next[n];
        e->id = strdup(jid->valuestring);
        e->title = strdup(cJSON_IsString(jtitle) && jtitle->valuestring[0] ? jtitle->valuestring : jid->valuestring);
        e->folder = strdup(folder);
        if (!e->id || !e->title || !e->folder) {
            free(e->id);
            free(e->title);
            free(e->folder);
            memset(e, 0, sizeof *e);
            continue;
        }

        static const char *const ICON_FIELDS[ICON_CANDIDATES] = {
            "extraLargeIcon", "mediumLargeIcon", "largeIcon", "icon", "mediumIcon"
        };
        for (int k = 0; k < ICON_CANDIDATES; k++) {
            const cJSON *jf = cJSON_GetObjectItemCaseSensitive(a, ICON_FIELDS[k]);
            if (cJSON_IsString(jf) && jf->valuestring[0]) {
                char *rp = resolve_app_path(jf->valuestring, folder);
                if (rp) e->icons[e->nicons++] = rp;
            }
        }

        const cJSON *jbg = cJSON_GetObjectItemCaseSensitive(a, "bgImage");
        if (cJSON_IsString(jbg) && jbg->valuestring[0]) {
            char *rp = resolve_app_path(jbg->valuestring, folder);
            if (rp) {
                if (!is_generic_art(rp)) e->art = rp;
                else free(rp);
            }
        }
        n++;
    }

    free_entries(apps->entries, apps->nentries);
    apps->entries = next;
    apps->nentries = n;
}

const char *apps_title(const Apps *apps, const char *id)
{
    const AppEntry *e = find_entry(apps, id);
    return e ? e->title : NULL;
}

const char *apps_folder(const Apps *apps, const char *id)
{
    const AppEntry *e = find_entry(apps, id);
    return (e && e->folder[0]) ? e->folder : NULL;
}

int apps_has_art(const Apps *apps, const char *id)
{
    const AppEntry *e = find_entry(apps, id);
    return e && e->art != NULL;
}

int apps_is_known(const Apps *apps, const char *id)
{
    return find_entry(apps, id) != NULL;
}

int apps_has(const Apps *apps, const char *id)
{
    return apps->nentries ? apps_is_known(apps, id) : -1;
}

/* ------------------------------------------------------------------ apps_list & system settings */

static char *joined(const char *a, const char *b, const char *c)
{
    StrBuf sb;
    sb_init(&sb);
    sb_puts(&sb, a);
    sb_puts(&sb, b);
    sb_puts(&sb, c);
    return sb_take(&sb);
}

static cJSON *build_api_apps_array(Apps *apps, const cJSON *raw_apps)
{
    apps_index_json(apps, raw_apps);
    cJSON *out = cJSON_CreateArray();
    if (!out) return NULL;

    const cJSON *a = NULL;
    cJSON_ArrayForEach(a, raw_apps) {
        if (!cJSON_IsObject(a)) continue;
        const cJSON *jvis = cJSON_GetObjectItemCaseSensitive(a, "visible");
        if (cJSON_IsFalse(jvis)) continue;
        const cJSON *jid = cJSON_GetObjectItemCaseSensitive(a, "id");
        if (!cJSON_IsString(jid) || is_hidden_app(jid->valuestring)) continue;

        const char *id = jid->valuestring;
        const AppEntry *e = find_entry(apps, id);
        const cJSON *jtitle = cJSON_GetObjectItemCaseSensitive(a, "title");
        const char *title = (cJSON_IsString(jtitle) && jtitle->valuestring[0]) ? jtitle->valuestring : id;

        char *enc = url_encode(id);
        char *icon_url = enc && e && e->nicons > 0 ? joined("/icon/", enc, "") : NULL;
        char *art_url = enc && e && e->art ? joined("/art/", enc, "") : NULL;
        free(enc);

        char color[8] = "";
        const cJSON *jic = cJSON_GetObjectItemCaseSensitive(a, "iconColor");
        const cJSON *jbgc = cJSON_GetObjectItemCaseSensitive(a, "bgColor");
        if (cJSON_IsString(jic)) apps_hex_color(jic->valuestring, color);
        if (!color[0] && cJSON_IsString(jbgc)) apps_hex_color(jbgc->valuestring, color);

        cJSON *item = cJSON_CreateObject();
        cJSON_AddStringToObject(item, "id", id);
        cJSON_AddStringToObject(item, "title", title);
        cJSON_AddStringToObject(item, "icon", icon_url ? icon_url : "");
        cJSON_AddStringToObject(item, "art", art_url ? art_url : "");
        free(icon_url);
        free(art_url);
        cJSON_AddStringToObject(item, "color", color);
        cJSON_AddBoolToObject(item, "removable", is_deletable_app(a));
        cJSON_AddItemToArray(out, item);
    }
    return out;
}

/* ------------------------------------------------------------------ the inputs, above the apps */

/* A device behind another on a port is "<the port's app>#<its CEC uniqueId>#<its address>" (control_inputs()). */
static int is_behind(const char *id)
{
    return strchr(id, '#') != NULL;
}

static int same_port(const char *a, const char *b)
{
    size_t n = strcspn(a, "#");
    return n == strcspn(b, "#") && strncmp(a, b, n) == 0;
}

/* Whether the port is on this device behind it, as eim has it (`lastUniqueId`) */
static int port_is_on(const cJSON *eim, const char *behind)
{
    const cJSON *d, *last = NULL;
    cJSON_ArrayForEach(d, js_get(eim, "devices")) {
        if (same_port(js_str(d, "appId"), behind)) last = js_get(d, "lastUniqueId");
    }
    return cJSON_IsNumber(last) && last->valuedouble == strtod(strchr(behind, '#') + 1, NULL);
}

static cJSON *input_item(const Apps *apps, const cJSON *eim, const cJSON *inputs, const cJSON *input,
                         const char *in_front, const cJSON *listed)
{
    const char *id = js_str(input, "appId"), *device = js_str(input, "device");
    int behind = is_behind(id);
    int receiver = 0;                               /* it's a port, and has devices behind it */
    int elsewhere = behind && !port_is_on(eim, id); /* its port is on another device than this one */
    const cJSON *other, *app;
    if (!behind) {
        cJSON_ArrayForEach(other, inputs) {
            const char *its = js_str(other, "appId");
            if (!is_behind(its) || !same_port(its, id)) continue;
            receiver = 1;
            if (port_is_on(eim, its)) elsewhere = 1;
        }
    }
    int place = 0; /* where webOS has it among its apps (Live TV isn't one to show, nor is a device behind another) */
    for (app = listed->child; app && strcmp(js_str(app, "id"), id) != 0; app = app->next) place++;

    char *port = strndup(id, strcspn(id, "#")), *enc = url_encode(port ? port : "");
    const AppEntry *e = find_entry(apps, port);
    char *icon = enc && e && e->nicons > 0 ? joined("/icon/", enc, "") : NULL;

    cJSON *item = cJSON_CreateObject();
    cJSON_AddStringToObject(item, "id", id);
    /* One name each: what's plugged in, else LG's for the port. A port with devices behind it keeps LG's: the signal's
     * name is then the one of the device it's on (a PS5 behind a soundbar, on the C3), which has a capsule of its own. */
    cJSON_AddStringToObject(item, "title", device[0] && !behind && !receiver ? device : js_str(input, "label"));
    cJSON_AddStringToObject(item, "device", "");
    cJSON_AddStringToObject(item, "icon", icon ? icon : ""); /* (Recents has them too) */
    cJSON_AddStringToObject(item, "art", js_str(app, "art"));
    cJSON_AddStringToObject(item, "color", js_str(app, "color"));
    cJSON_AddFalseToObject(item, "removable");
    cJSON_AddTrueToObject(item, "input");
    cJSON_AddBoolToObject(item, "listed", app != NULL);
    cJSON_AddNumberToObject(item, "place", app ? place : -1); /* (its tile's, once nothing's plugged in) */
    cJSON_AddBoolToObject(item, "active", in_front && same_port(in_front, id) && !elsewhere); /* its green dot */
    free(port);
    free(enc);
    free(icon);
    return item;
}

/* One record per input, even when it's in both locations or webOS also lists it as an app. */
static cJSON *with_inputs(const Apps *apps, const cJSON *eim, cJSON *listed)
{
    cJSON *cfg = config_read();
    int mode = inputs_mode(js_get(cfg, "prefs"));
    cJSON_Delete(cfg);
    cJSON *inputs = control_inputs(eim, apps_is_known(apps, CONTROL_LIVE_TV)), *row = cJSON_CreateArray(), *app;
    const char *in_front = NULL; /* the port in front last (a device behind another opens its port's app) */
    int64_t at = 0;
    const cJSON *d;
    cJSON_ArrayForEach(d, inputs) {
        int64_t then = recent_at(apps, js_str(d, "appId"), NULL);
        if (then <= at || !cJSON_IsTrue(js_get(d, "plugged"))) continue;
        in_front = js_str(d, "appId");
        at = then;
    }
    cJSON_ArrayForEach(d, inputs) {
        const char *id = js_str(d, "appId");
        const char *port = !strncmp(id, "com.webos.app.hdmi", 18) ? id + 18 : "";
        int physical = *port && strspn(port, "0123456789") == strlen(port);
        int plugged = cJSON_IsTrue(js_get(d, "plugged"));
        int grid = (mode & INPUTS_GRID) && (plugged || physical);
        int capsule = (mode & INPUTS_ROW) && plugged;
        if (!capsule && !grid) continue;
        cJSON *item = input_item(apps, eim, inputs, d, in_front, listed);
        if (!capsule) cJSON_DeleteItemFromObjectCaseSensitive(item, "input");
        if (grid) {
            cJSON_AddTrueToObject(item, "hdmiGrid");
            if (physical && (!plugged || !*js_str(item, "title"))) {
                const char *label = "";
                if (!plugged) {
                    /* control_inputs can substitute the device ID for a missing TV label. */
                    const cJSON *dev;
                    cJSON_ArrayForEach(dev, js_get(eim, "devices")) {
                        if (strcmp(js_str(dev, "appId"), id)) continue;
                        label = js_str(dev, "label");
                        break;
                    }
                }
                char *fallback = *label ? NULL : joined("HDMI ", port, "");
                if (*label || fallback) js_set(item, "title", cJSON_CreateString(*label ? label : fallback));
                free(fallback);
            }
        }
        cJSON_AddItemToArray(row, item);
    }
    cJSON_Delete(inputs);

    int n = cJSON_GetArraySize(row);
    while ((app = cJSON_DetachItemFromArray(listed, 0)) != NULL) {
        int i = 0, in_row = 0;
        for (d = row->child; i < n; d = d->next, i++) in_row |= !strcmp(js_str(d, "id"), js_str(app, "id"));
        if (in_row) cJSON_Delete(app);
        else cJSON_AddItemToArray(row, app);
    }
    cJSON_Delete(listed);
    return row;
}

/* webOS's apps are asked for once for all who want them within a few seconds: a return to Home+ brings two or three, and its
 * answer is long (every app's whole description), to be written by SAM and read here. What's kept of it is the launcher's list. */
static void on_apps_reply(const cJSON *payload, void *ctx)
{
    Apps *apps = ctx;
    const cJSON *arr = js_get(payload, "apps");
    char *why = NULL;
    apps->asking = 0;
    if (cJSON_IsArray(arr)) {
        cJSON *listed = build_api_apps_array(apps, arr);
        if (listed) {
            cJSON_Delete(apps->listed);
            apps->listed = listed;
            apps->listed_at = arr->child ? monotonic_ms() : 0; /* (none at all: webOS isn't up yet) */
        } else {
            why = strdup("out of memory");
        }
    } else {
        const char *said = js_str(payload, "errorText");
        why = joined("the TV didn't list its apps: ", said[0] ? said : "no answer", "");
    }
    Want *w = apps->wants;
    apps->wants = NULL;
    while (w) {
        Want *next = w->next;
        w->cb(cJSON_IsArray(arr) && !why ? NULL : why ? why : "the TV didn't list its apps: no answer", w->ctx);
        free(w);
        w = next;
    }
    free(why);
}

static void ask_apps(Apps *apps)
{
    apps->asking = 1; /* (it may be answered before this returns) */
    apps->asked_at = monotonic_ms();
    LunaCallId id = luna_call(LUNA_APPMGR "/listApps", "{}", 0, on_apps_reply, apps);
    if (!id) on_apps_reply(NULL, apps);
    else if (apps->asking) apps->asking = id;
}

static void want_apps(Apps *apps, void (*cb)(const char *why, void *ctx), void *ctx)
{
    if (!apps->asking && apps->listed_at && monotonic_ms() - apps->listed_at < LISTED_MS) {
        cb(NULL, ctx);
        return;
    }
    Want *w = calloc(1, sizeof *w), **end = &apps->wants;
    if (!w) {
        cb("out of memory", ctx);
        return;
    }
    w->cb = cb;
    w->ctx = ctx;
    while (*end) end = &(*end)->next;
    *end = w;
    if (!apps->asking) ask_apps(apps);
}

static void nobody(const char *why, void *ctx) { (void)why, (void)ctx; }

/* The same, from the last list however old it is, which is asked for again behind: for what a panel shows as it opens */
static void want_known(Apps *apps, void (*cb)(const char *why, void *ctx), void *ctx)
{
    if (!apps->listed || !apps->listed->child) {
        want_apps(apps, cb, ctx);
        return;
    }
    want_apps(apps, nobody, NULL);
    cb(NULL, ctx);
}

/* Home+ is in front, and asks next: what was installed or deleted elsewhere meanwhile is to show. (The launcher may have
 * been quicker than webOS's word of it: then it's asked for already.) */
void apps_look(Apps *apps)
{
    if (monotonic_ms() - apps->asked_at > 1000) apps_again(apps);
    want_apps(apps, nobody, NULL);
}

void apps_again(Apps *apps)
{
    apps->listed_at = 0;
    if (!apps->asking) return;
    luna_cancel(apps->asking); /* (its answer may be from before the change) */
    ask_apps(apps);
}

typedef struct {
    Apps *apps;
    AppsJsonCb cb;
    void *ctx;
    Inputs *inputs; /* NULL: the apps alone */
    cJSON *listed;
} ListOp;

static void on_list_inputs(const cJSON *eim, void *ctx)
{
    ListOp op = *(ListOp *)ctx;
    free(ctx);
    if (eim) op.listed = with_inputs(op.apps, eim, op.listed);
    if (op.cb) op.cb(0, op.listed, NULL, op.ctx);
    cJSON_Delete(op.listed);
}

static void fail(AppsJsonCb cb, void *ctx, const char *why)
{
    LangProblem *p = problem_raw(why);
    if (cb) cb(-1, NULL, p, ctx);
    problem_free(p);
}

static void on_listed(const char *why, void *ctx)
{
    ListOp *op = ctx;
    if (!why && !(op->listed = cJSON_Duplicate(op->apps->listed, 1))) why = "out of memory";
    if (why) {
        fail(op->cb, op->ctx, why);
        free(op);
        return;
    }
    /* (no apps at all is no list yet: the launcher keeps asking, and inputs would have it stop) */
    inputs_ask(op->apps->listed_at ? op->inputs : NULL, on_list_inputs, op);
}

static void list(Apps *apps, Inputs *inputs, int known, AppsJsonCb cb, void *ctx)
{
    ListOp *op = apps ? calloc(1, sizeof *op) : NULL;
    if (!op) {
        fail(cb, ctx, apps ? "out of memory" : "the TV didn't list its apps: no answer");
        return;
    }
    *op = (ListOp){ .apps = apps, .cb = cb, .ctx = ctx, .inputs = inputs };
    (known ? want_known : want_apps)(apps, on_listed, op);
}

void apps_list(Apps *apps, AppsJsonCb cb, void *ctx)
{
    list(apps, NULL, 0, cb, ctx);
}

void apps_list_known(Apps *apps, AppsJsonCb cb, void *ctx)
{
    list(apps, NULL, 1, cb, ctx);
}

void apps_list_with_inputs(Apps *apps, AppsJsonCb cb, void *ctx)
{
    list(apps, apps ? apps->inputs : NULL, 0, cb, ctx);
}

static void on_system_listed(const char *why, void *ctx)
{
    ListOp *op = ctx;
    Apps *apps = op->apps;
    AppsJsonCb cb = op->cb;
    void *uctx = op->ctx;
    free(op);

    cJSON *root = cJSON_CreateObject();
    cJSON *settings = cJSON_AddArrayToObject(root, "settings");
    size_t nset = sizeof SETTINGS_APPS / sizeof SETTINGS_APPS[0];
    for (size_t i = 0; i < nset; i++) {
        if (!why && find_entry(apps, SETTINGS_APPS[i].id)) {
            cJSON *o = cJSON_CreateObject();
            cJSON_AddStringToObject(o, "id", SETTINGS_APPS[i].id);
            cJSON_AddStringToObject(o, "label", tr(SETTINGS_APPS[i].label));
            cJSON_AddItemToArray(settings, o);
        }
    }

    if (cb) cb(0, root, NULL, uctx);
    cJSON_Delete(root);
}

void apps_system_settings(Apps *apps, AppsJsonCb cb, void *ctx)
{
    ListOp *op = apps ? calloc(1, sizeof *op) : NULL;
    if (!op) {
        fail(cb, ctx, "out of memory");
        return;
    }
    op->apps = apps;
    op->cb = cb;
    op->ctx = ctx;
    want_known(apps, on_system_listed, op);
}

/* ------------------------------------------------------------------ apps_running */

typedef struct {
    Apps *apps;
    AppsJsonCb cb; /* NULL once answered */
    void *ctx;
    int got_running;
    int got_apps;
    cJSON *running_reply;
    cJSON *apps_arr;
} RunningOp;

typedef struct {
    const cJSON *app;
    int64_t at;
} RankedRunning;

static int cmp_ranked_running(const void *a, const void *b)
{
    const RankedRunning *ra = a;
    const RankedRunning *rb = b;
    if (rb->at > ra->at) return 1;
    if (rb->at < ra->at) return -1;
    return 0;
}

static void running_maybe_finish(RunningOp *op)
{
    if (!op->got_running || !op->got_apps) return;

    Apps *apps = op->apps;
    AppsJsonCb cb = op->cb;
    void *uctx = op->ctx;

    if (!cb || !op->apps_arr) {
        cJSON_Delete(op->running_reply);
        cJSON_Delete(op->apps_arr);
        free(op);
        fail(cb, uctx, "out of memory"); /* (cb: none when the app list's failure was the answer) */
        return;
    }

    const cJSON *r = op->running_reply;
    const cJSON *rarr = r ? cJSON_GetObjectItemCaseSensitive(r, "running") : NULL;
    int running_ok = r && !cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(r, "returnValue"));

    /* Collect running ids set (small list, typically <32) */
    size_t nrun = cJSON_IsArray(rarr) ? (size_t)cJSON_GetArraySize(rarr) : 0;
    const char **run_ids = nrun > 0 ? calloc(nrun, sizeof *run_ids) : NULL;
    size_t nvalid = 0;
    if (run_ids) {
        const cJSON *x = NULL;
        cJSON_ArrayForEach(x, rarr) {
            const cJSON *jid = cJSON_GetObjectItemCaseSensitive(x, "id");
            if (cJSON_IsString(jid) && jid->valuestring[0]) {
                int dup = 0;
                for (size_t k = 0; k < nvalid; k++) {
                    if (strcmp(run_ids[k], jid->valuestring) == 0) { dup = 1; break; }
                }
                if (!dup) run_ids[nvalid++] = jid->valuestring;
            }
        }
    }

    /* Prune stopped apps from lastUsed */
    if (running_ok) {
        size_t i = 0;
        while (i < apps->nrecents) {
            int alive = 0;
            for (size_t k = 0; k < nvalid; k++) {
                if (strcmp(apps->recents[i].id, run_ids[k]) == 0) { alive = 1; break; }
            }
            if (!alive) recent_remove_at(apps, i);
            else i++;
        }
        save_recents(apps);
    }

    /* Join running + visible home-screen apps + lastUsed, newest first */
    RankedRunning *ranked = nvalid > 0 ? calloc(nvalid, sizeof *ranked) : NULL;
    size_t nranked = 0;
    if (ranked) {
        for (size_t k = 0; k < nvalid; k++) {
            int has_recent = 0;
            int64_t at = recent_at(apps, run_ids[k], &has_recent);
            if (!has_recent) continue;
            const cJSON *a = NULL;
            cJSON_ArrayForEach(a, op->apps_arr) {
                const cJSON *jid = cJSON_GetObjectItemCaseSensitive(a, "id");
                if (cJSON_IsString(jid) && strcmp(jid->valuestring, run_ids[k]) == 0) {
                    ranked[nranked].app = a;
                    ranked[nranked].at = at;
                    nranked++;
                    break;
                }
            }
        }
        if (nranked > 1) stable_sort(ranked, nranked, sizeof *ranked, cmp_ranked_running);
    }

    cJSON *root = cJSON_CreateObject();
    cJSON *out_arr = cJSON_AddArrayToObject(root, "apps");
    for (size_t i = 0; i < nranked; i++) {
        cJSON_AddItemToArray(out_arr, cJSON_Duplicate(ranked[i].app, 1));
    }

    free(ranked);
    free(run_ids);
    cJSON_Delete(op->running_reply);
    cJSON_Delete(op->apps_arr);
    free(op);

    if (cb) cb(0, root, NULL, uctx);
    cJSON_Delete(root);
}

static void on_running_luna(const cJSON *payload, void *ctx)
{
    RunningOp *op = ctx;
    op->got_running = 1;
    op->running_reply = payload ? cJSON_Duplicate(payload, 1) : NULL;
    running_maybe_finish(op);
}

static void on_running_apps(int err, const cJSON *result, const LangProblem *prob, void *ctx)
{
    RunningOp *op = ctx;
    op->got_apps = 1;
    if (err != 0 || !result) {
        AppsJsonCb cb = op->cb;
        op->cb = NULL;
        if (cb) cb(-1, NULL, prob, op->ctx);
    } else {
        op->apps_arr = cJSON_Duplicate(result, 1);
    }
    running_maybe_finish(op);
}

void apps_running(Apps *apps, AppsJsonCb cb, void *ctx)
{
    RunningOp *op = apps ? calloc(1, sizeof *op) : NULL;
    if (!op) {
        fail(cb, ctx, "out of memory");
        return;
    }
    op->apps = apps;
    op->cb = cb;
    op->ctx = ctx;
    if (!luna_call(LUNA_APPMGR "/running", "{}", 0, on_running_luna, op)) {
        on_running_luna(NULL, op);
    }
    apps_list_with_inputs(apps, on_running_apps, op);
}

/* ------------------------------------------------------------------ apps_close */

typedef struct {
    Apps *apps;
    char **ids;
    size_t nids;
    size_t idx;
    AppsJsonCb cb;
    void *ctx;
} CloseOp;

static void close_next(CloseOp *op);

static void on_close_one(const cJSON *payload, void *ctx)
{
    (void)payload;
    CloseOp *op = ctx;
    recent_delete_nosave(op->apps, op->ids[op->idx]);
    op->idx++;
    close_next(op);
}

static void close_next(CloseOp *op)
{
    if (op->idx < op->nids) {
        cJSON *p = cJSON_CreateObject();
        cJSON_AddStringToObject(p, "id", op->ids[op->idx]);
        LunaCallId cid = luna_call_obj(LUNA_APPMGR "/closeByAppId", p, 0, on_close_one, op);
        cJSON_Delete(p);
        if (!cid) on_close_one(NULL, op);
        return;
    }

    save_recents(op->apps);

    cJSON *closed_arr = cJSON_CreateArray();
    for (size_t i = 0; i < op->nids; i++) {
        cJSON_AddItemToArray(closed_arr, cJSON_CreateString(op->ids[i]));
        free(op->ids[i]);
    }
    free(op->ids);

    char *logged = cJSON_PrintUnformatted(closed_arr);
    log_msg("closed %s", logged ? logged : "[]");
    free(logged);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "returnValue", 1);
    cJSON_AddItemToObject(root, "closed", closed_arr);

    AppsJsonCb cb = op->cb;
    void *uctx = op->ctx;
    free(op);

    if (cb) cb(0, root, NULL, uctx);
    cJSON_Delete(root);
}

static void on_close_all_running(int err, const cJSON *result, const LangProblem *prob, void *ctx)
{
    CloseOp *op = ctx;
    if (err != 0 || !result) {
        AppsJsonCb cb = op->cb;
        void *uctx = op->ctx;
        free(op);
        if (cb) cb(-1, NULL, prob, uctx);
        return;
    }
    const cJSON *arr = cJSON_GetObjectItemCaseSensitive(result, "apps");
    size_t n = cJSON_IsArray(arr) ? (size_t)cJSON_GetArraySize(arr) : 0;
    if (n > 0) {
        op->ids = calloc(n, sizeof *op->ids);
        if (op->ids) {
            const cJSON *a = NULL;
            cJSON_ArrayForEach(a, arr) {
                const cJSON *jid = cJSON_GetObjectItemCaseSensitive(a, "id");
                if (cJSON_IsString(jid) && jid->valuestring[0]) {
                    op->ids[op->nids] = strdup(jid->valuestring);
                    if (op->ids[op->nids]) op->nids++;
                }
            }
        }
    }
    close_next(op);
}

void apps_close(Apps *apps, const char *id, int close_all, AppsJsonCb cb, void *ctx)
{
    CloseOp *op = apps ? calloc(1, sizeof *op) : NULL;
    if (!op) {
        fail(cb, ctx, "out of memory");
        return;
    }
    op->apps = apps;
    op->cb = cb;
    op->ctx = ctx;

    if (close_all) {
        apps_running(apps, on_close_all_running, op);
        return;
    }
    if (id && id[0]) {
        op->ids = calloc(1, sizeof *op->ids);
        if (op->ids) {
            op->ids[0] = strdup(id);
            if (op->ids[0]) op->nids = 1;
        }
    }
    close_next(op);
}

/* ------------------------------------------------------------------ apps_remove */

typedef struct {
    Apps *apps;
    char *id;
    int is_dev;
    AppsJsonCb cb;
    void *ctx;
} RemoveOp;

static void on_remove_done(const cJSON *payload, void *ctx)
{
    RemoveOp *op = ctx;
    Apps *apps = op->apps;
    AppsJsonCb cb = op->cb;
    void *uctx = op->ctx;

    if (!payload || cJSON_IsFalse(cJSON_GetObjectItemCaseSensitive(payload, "returnValue"))) {
        const cJSON *et = payload ? cJSON_GetObjectItemCaseSensitive(payload, "errorText") : NULL;
        const char *msg = (cJSON_IsString(et) && et->valuestring[0])
            ? et->valuestring : tn("the TV didn't delete it");
        LangProblem *p = problem_raw(msg);
        free(op->id);
        free(op);
        if (cb) cb(-1, NULL, p, uctx);
        problem_free(p);
        return;
    }

    log_msg("deleted %s %s", op->id, op->is_dev ? "(developer app)" : "");
    apps_again(apps);
    apps_forget_recent(apps, op->id);

    cJSON *root = cJSON_CreateObject();
    cJSON_AddBoolToObject(root, "returnValue", 1);
    cJSON_AddStringToObject(root, "deleted", op->id);
    free(op->id);
    free(op);

    if (cb) cb(0, root, NULL, uctx);
    cJSON_Delete(root);
}

static void on_remove_list_apps(const cJSON *payload, void *ctx)
{
    RemoveOp *op = ctx;
    const cJSON *arr = payload ? cJSON_GetObjectItemCaseSensitive(payload, "apps") : NULL;
    if (cJSON_IsArray(arr)) apps_index_json(op->apps, arr);

    const cJSON *found = NULL;
    if (cJSON_IsArray(arr)) {
        const cJSON *a = NULL;
        cJSON_ArrayForEach(a, arr) {
            const cJSON *jid = cJSON_GetObjectItemCaseSensitive(a, "id");
            if (cJSON_IsString(jid) && strcmp(jid->valuestring, op->id) == 0) {
                found = a;
                break;
            }
        }
    }

    if (!found || !is_deletable_app(found)) {
        const cJSON *jt = found ? cJSON_GetObjectItemCaseSensitive(found, "title") : NULL;
        const char *label = (cJSON_IsString(jt) && jt->valuestring[0]) ? jt->valuestring : op->id;
        LangProblem *p = problem("%s can't be deleted", label);
        AppsJsonCb cb = op->cb;
        void *uctx = op->ctx;
        free(op->id);
        free(op);
        if (cb) cb(-1, NULL, p, uctx);
        problem_free(p);
        return;
    }

    const cJSON *jf = cJSON_GetObjectItemCaseSensitive(found, "folderPath");
    op->is_dev = (cJSON_IsString(jf) && strncmp(jf->valuestring, "/media/developer/", 17) == 0);

    cJSON *params = cJSON_CreateObject();
    const char *uri;
    if (op->is_dev) {
        uri = "luna://com.webos.appInstallService/dev/remove";
        cJSON_AddStringToObject(params, "id", op->id);
    } else {
        uri = LUNA_APPMGR "/removeLaunchPoint";
        char *lp = joined(op->id, "_default", "");
        cJSON_AddStringToObject(params, "launchPointId", lp ? lp : "");
        free(lp);
    }

    LunaCallId cid = luna_call_obj(uri, params, 0, on_remove_done, op);
    cJSON_Delete(params);
    if (!cid) on_remove_done(NULL, op);
}

void apps_remove(Apps *apps, const char *id, AppsJsonCb cb, void *ctx)
{
    RemoveOp *op = apps ? calloc(1, sizeof *op) : NULL;
    if (op) op->id = strdup(id ? id : "");
    if (!op || !op->id) {
        free(op);
        fail(cb, ctx, "out of memory");
        return;
    }
    op->apps = apps;
    op->cb = cb;
    op->ctx = ctx;
    if (!luna_call(LUNA_APPMGR "/listApps", "{}", 0, on_remove_list_apps, op)) {
        on_remove_list_apps(NULL, op);
    }
}

/* ------------------------------------------------------------------ local icon/art serving */

static int resolve_image_from_index(const Apps *apps, AppsImgKind kind, const char *id,
                                    char *out, size_t cap)
{
    const AppEntry *e = find_entry(apps, id);
    if (!e) {
        log_msg("image: unknown app %s", id);
        return 0;
    }
    if (!e->folder[0]) return 0;

    if (kind == APPS_IMG_ICON) {
        for (int i = 0; i < e->nicons; i++) {
            if (inside_app(e->icons[i], e->folder, out, cap)) return 1;
        }
        if (guess_icon(e->folder, out, cap)) return 1;
        cJSON *files = cJSON_CreateArray();
        for (int i = 0; i < e->nicons; i++) cJSON_AddItemToArray(files, cJSON_CreateString(e->icons[i]));
        char *s = cJSON_PrintUnformatted(files);
        cJSON_Delete(files);
        log_msg("image: no icon file for %s %s folder %s", id, s ? s : "[]", e->folder);
        free(s);
        return 0;
    }
    if (e->art && inside_app(e->art, e->folder, out, cap)) return 1;
    return 0;
}

typedef struct {
    Apps *apps;
    AppsImgKind kind;
    char *id;
    AppsFileCb cb;
    void *ctx;
} ImgFileOp;

static void on_img_listed(const char *why, void *ctx)
{
    ImgFileOp *op = ctx;
    (void)why; /* (then it's an app nobody knows) */
    char path[PATH_MAX];
    int ok = resolve_image_from_index(op->apps, op->kind, op->id, path, sizeof path);
    AppsFileCb cb = op->cb;
    void *uctx = op->ctx;
    free(op->id);
    free(op);
    if (cb) cb(ok ? path : NULL, uctx);
}

void apps_image_file(Apps *apps, AppsImgKind kind, const char *id, AppsFileCb cb, void *ctx)
{
    if (!apps || !id || !id[0]) {
        if (cb) cb(NULL, ctx);
        return;
    }
    if (find_entry(apps, id)) {
        char path[PATH_MAX];
        int ok = resolve_image_from_index(apps, kind, id, path, sizeof path);
        if (cb) cb(ok ? path : NULL, ctx);
        return;
    }

    ImgFileOp *op = calloc(1, sizeof *op);
    if (!op) {
        if (cb) cb(NULL, ctx);
        return;
    }
    op->apps = apps;
    op->kind = kind;
    op->id = strdup(id);
    op->cb = cb;
    op->ctx = ctx;
    if (!op->id) {
        free(op);
        if (cb) cb(NULL, ctx);
        return;
    }
    want_apps(apps, on_img_listed, op);
}

typedef struct {
    HttpReq *req;
    int closed;
} ServeMediaCtx;

static void on_serve_media_close(HttpReq *req, void *ctx)
{
    (void)req;
    ServeMediaCtx *sc = ctx;
    sc->closed = 1;
    sc->req = NULL;
}

static void on_serve_media_file(const char *file_path, void *ctx)
{
    ServeMediaCtx *sc = ctx;
    HttpReq *req = sc->req;
    int closed = sc->closed;
    free(sc);

    if (closed || !req || !http_req_is_open(req)) return;
    if (!file_path) {
        http_reply_empty(req, 404);
        return;
    }
    size_t len = 0;
    char *data = read_file_all(file_path, MAX_LOCAL_IMAGE_BYTES, &len);
    if (!data) {
        http_reply_empty(req, 404);
        return;
    }
    const char *mime = apps_mime_for_path(file_path);
    http_reply(req, 200, mime ? mime : "application/octet-stream",
               "Cache-Control: max-age=604800\r\n", data, len);
    free(data);
}

static void serve_media(Apps *apps, HttpReq *req, AppsImgKind kind, const char *encoded_id)
{
    if (!apps || !req || !encoded_id || !encoded_id[0]) {
        if (req) http_reply_empty(req, 404);
        return;
    }
    char *id = url_decode(encoded_id, 0);
    if (!id || !id[0]) {
        free(id);
        http_reply_empty(req, 404);
        return;
    }

    ServeMediaCtx *sc = calloc(1, sizeof *sc);
    if (!sc) {
        free(id);
        http_reply_empty(req, 500);
        return;
    }
    sc->req = req;
    http_req_hold(req, on_serve_media_close, sc);
    apps_image_file(apps, kind, id, on_serve_media_file, sc);
    free(id);
}

void apps_serve_icon(Apps *apps, HttpReq *req, const char *encoded_id)
{
    serve_media(apps, req, APPS_IMG_ICON, encoded_id);
}

void apps_serve_art(Apps *apps, HttpReq *req, const char *encoded_id)
{
    serve_media(apps, req, APPS_IMG_ART, encoded_id);
}

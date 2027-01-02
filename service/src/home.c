/* Home+'s service: the Home button, and what else Home+ changes on the TV. See home.h; CLAUDE.md has what was found out
 * on the TV (Known TV quirks). */
#include "home.h"
#include "js.h"
#include "service.h"
#include "util.h"

#include <dirent.h>
#include <errno.h>
#include <fcntl.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <sys/stat.h>
#include <unistd.h>

#ifdef __linux__
#include <sys/inotify.h>
#elif defined(__APPLE__)
#include <sys/event.h>
#endif

#define APPMGR "luna://com.webos.applicationManager"
#define SYSUI  "luna://com.webos.service.systemUIManager"
#define PANEL_REMOVAL_MS 5000 /* the panel's window goes first, then Home+ whatever became of it */
#define HOOK_SERVICE "org.webosbrew.inputhook.service"
#define ENDING "the service is ending" /* what whoever still waits is told as Home is freed */

/* How a step ended: ok, or err, which is the callee's to free */
typedef DefaultHomeHookDone StepCb;
typedef void (*YesNoCb)(int yes, void *ctx);
typedef void (*JobCb)(int ok, const char *said, void *ctx); /* said: what it wrote, or why it failed */

/* A call to the bus. Its cb runs once, with NULL when the call couldn't be made or Home is freed first. */
typedef struct BusCall {
    Home *h;
    LunaCallId id;
    LunaCallCb cb;
    void *ctx;
    int asking; /* in luna_call(): it may be answered before its id is known */
    int over;
    struct BusCall *next;
} BusCall;

/* A command of the TV's, on a thread of its own. h is NULL once nobody waits for it (Home has been freed). */
typedef struct Job {
    Home *h;
    char *argv[5];
    char *out;
    int ran, status, error;
    JobCb cb;
    void *ctx;
    struct Job *next;
} Job;

/* A timer nothing calls off but Home's end */
typedef struct Later {
    Home *h;
    LoopTimerId id;
    void (*fn)(void *ctx);
    void *ctx;
    struct Later *next;
} Later;

typedef struct Waiter {
    YesNoCb cb;
    void *ctx;
    struct Waiter *next;
} Waiter;

typedef struct Apply {
    StepCb cb;
    void *ctx;
    struct Apply *next;
} Apply;

/* An app, and when something was last heard of it: by the clock, and since the TV came on (which its clock being set doesn't move) */
typedef struct Stamp {
    char *app;
    int64_t at, up;
    struct Stamp *next;
} Stamp;

typedef struct {
    Home *h;
    const char *name, *uri;
    int quiet; /* its end isn't said in the log */
    LunaSubMsgCb on_msg;
    void (*on_start)(void *ctx);
    LunaSubId id;
} Watch;

/* The Home button tried for a minute, until its owner keeps it. mode is NULL when there's none; until is 0 while it's
 * still being put in place. */
typedef struct {
    char id[33];
    const char *mode;
    int welcome; /* asked on the welcome steps, which go on after it */
    int64_t until;
    LoopTimerId timer;
} Trial;

/* Where things are, each its own memory (nothing else goes in here: home_free() goes through them) */
typedef struct {
    char *app;                                          /* the folder the launcher is installed in */
    char *initd, *boot_script;                          /* Homebrew Channel's init.d, and the link in it */
    char *boot_log, *boot_log_before, *boots_log;       /* what the boot script writes, and the start-ups' history */
    char *hook, *binds;                                 /* LG Input Hook's folder, and its binds in it */
    char *hook_service, *hook_mark;                     /* its service, and what that leaves in /tmp once it's loaded */
    char *hook_tried;                                   /* a dot for each time Home+ asked it to start, in /tmp too */
    char *home_script, *settings_script, *input_script; /* what Home+'s binds run, beside them */
    char *key_program, *settings_key;                   /* what those run, in Home+'s service; and what 0.11's bind did */
    char *elevation, *mounts, *mountinfo;
    char *mount_bin, *umount_bin, *ls_control_bin;
} Paths;

struct Home {
    Loop *loop;
    WorkPool *work;
    Paths at;
    char *version;
    int binds_retry_ms;
    int trial_ms;
    int uninstall_delay_ms;
    int uninstall_wait_ms;
    int uninstall_poll_ms;
    int start_ms;
    int coming_ms;
    int skip_startup_timers;

    void (*on_emit)(const char *event, void *ctx);
    void (*on_foreground_changed)(const char *app_id, void *ctx);
    void (*on_app_life)(const char *app_id, const char *event, void *ctx);
    void (*on_stop_overlay)(void *ctx);
    void (*probe_piccap)(HomePiccapDone done, void *dctx, void *ctx);
    int (*is_root_fn)(void *ctx);
    cJSON *(*read_config_fn)(void *ctx);
    int (*write_config_fn)(const cJSON *cfg, void *ctx);
    const char *(*config_dir_fn)(void *ctx);
    const char *(*config_path_fn)(void *ctx);
    void *ctx;

    BootHistory *boot_history;
    ReloadGuard *reload_guard;
    KeyFilter *keyfilter;
    HomeChooser *chooser;
    DefaultHome *default_home;

    /* What's under way. closing: Home is being freed, so all of it ends now, and nothing new starts. */
    BusCall *calls;
    Job *jobs;
    Later *laters;
    int closing;

    char key_token[49];
    int uninstalling; /* Remove Home+ has run: never take the Home button or make setup files again */

    /* the app in front ("" for none), and the takeover of LG's home screen */
    char *last_foreground;
    int64_t last_takeover;
    int takeover_landed; /* did the launcher reach the front after the last one? */

    int64_t start_until; /* the TV is starting until then (monotonic), and Home+ hasn't been in front; 0: that's over */
    int start_opened;    /* Home+ was opened for it, over LG's home screen */

    Stamp *coming;     /* apps SAM is starting or bringing back to the front */
    Stamp *quit;       /* apps that closed */
    char *emptied_app; /* the app that left the front with nothing after it, and when */
    int64_t emptied_at;

    int tv_on;
    char *power_state;
    int power_generation;
    int64_t wake_until;
    int home_before_standby;
    int wake_from_home;
    LoopTimerId wake_timer, wake_look_timer, wake_end_timer;
    char *wake_timer_app;
    int wake_generation;
    int wake_pending;
    int wake_direct;
    char *wake_input;

    /* LG Home's page, looked at once: it doesn't change while the service runs. NULL when it can't be redirected. */
    int lg_checked, lg_checking;
    char *lg_page;
    int lg_none; /* LG Home is no app on this TV: webOS 4.0's is a part of the compositor */
    Waiter *lg_waiters;

    char *redirect_target; /* the page Home+'s is mounted over, if it is */
    int left_running;
    Waiter *left_waiters;

    Apply *applies; /* the first is under way while applying */
    int applying;

    Trial trial;
    int changing_home;

    char *binds_bad; /* why LG Input Hook's binds couldn't be read, said once in the log */
    int binds_fd;
#ifdef __APPLE__
    int binds_dir_fd, binds_file_fd;
#endif
    LoopTimerId binds_timer, binds_retry_timer;

    /* LG Input Hook, when it isn't running (look_at_hook()) */
    LoopTimerId hook_timer;
    int hook_tries;    /* in this start-up of the TV, also the ones of the service before this one */
    int hook_starting; /* asked to, and it hasn't answered */
    Waiter *hook_waiters;

    LoopTimerId home_mode_timer, boot_script_timer;
    int64_t uninstall_until;
    int elevation_left; /* files of it that went after the package */
    Watch life, power, foreground;
};

static const char *const OUR_IDS[] = { HOME_NATIVE_ID, HOME_OLD_ID, "com.atvlauncher.native", "com.atvlauncher.app" };

/* ------------------------------------------------------------------ texts, files and config.json */

static const char *text(const char *s)
{
    return s ? s : "";
}

static void set_text(char **to, const char *s)
{
    char *copy = s ? strdup(s) : NULL;
    free(*to);
    *to = copy;
}

static int exists(const char *path)
{
    return access(path, F_OK) == 0;
}

static char *parent_dir(const char *path)
{
    size_t n = strlen(path);
    while (n > 1 && path[n - 1] == '/') n--;
    while (n && path[n - 1] != '/') n--;
    while (n > 1 && path[n - 1] == '/') n--;
    return n ? strndup(path, n) : strdup(".");
}

/* "what: why", from errno */
static LangProblem *sys_problem(const char *what)
{
    char *said = lang_fmt_dup("%s: %s", what, strerror(errno));
    LangProblem *p = problem_raw(said ? said : what);
    free(said);
    return p;
}

static int as_root(const Home *h)
{
    return h->is_root_fn ? h->is_root_fn(h->ctx) : is_root();
}

static const char *cfg_dir(const Home *h)
{
    return text(h->config_dir_fn ? h->config_dir_fn(h->ctx) : config_dir_path());
}

static cJSON *read_cfg(const Home *h)
{
    cJSON *cfg = h->read_config_fn ? h->read_config_fn(h->ctx) : config_read();
    return cfg ? cfg : cJSON_CreateObject();
}

/* These return 1, or 0 and why in *err */
static int save_cfg(const Home *h, const cJSON *cfg, LangProblem **err)
{
    if ((h->write_config_fn ? h->write_config_fn(cfg, h->ctx) : config_write(cfg)) == 0) return 1;
    *err = sys_problem("cannot write config.json");
    return 0;
}

static int remove_files(char *const files[], int n, LangProblem **err)
{
    for (int i = 0; i < n; i++) {
        if (unlink(files[i]) == 0 || errno == ENOENT) continue;
        *err = sys_problem(files[i]);
        return 0;
    }
    return 1;
}

static const char *target_of(const cJSON *cfg)
{
    const char *target = js_str(cfg, "homeTarget");
    return *target ? target : HOME_NATIVE_ID;
}

static int is_lg_home(const char *app)
{
    return !strcmp(app, HOME_LG_ID) || !strcmp(app, HOME_LG_NEW_ID);
}

/* One of the apps that count as LG's home screen (homeApps) */
static int is_home_app(const cJSON *cfg, const char *app)
{
    const cJSON *apps = js_get(cfg, "homeApps"), *a;
    if (!cJSON_IsArray(apps) || !apps->child) return is_lg_home(app);
    cJSON_ArrayForEach(a, apps) {
        if (cJSON_IsString(a) && !strcmp(a->valuestring, app)) return 1;
    }
    return 0;
}

/* ------------------------------------------------------------------ the bus, commands and timers */

static void call_over(const cJSON *answer, void *arg)
{
    BusCall *c = arg, **p = &c->h->calls;
    while (*p && *p != c) p = &(*p)->next;
    if (*p) *p = c->next;
    if (c->cb) c->cb(answer, c->ctx);
    if (c->asking) c->over = 1;
    else free(c);
}

/* uri with {key: id}, or {} without a key */
static void ask(Home *h, const char *uri, const char *key, const char *id, LunaCallCb cb, void *ctx)
{
    BusCall *c = h->closing ? NULL : calloc(1, sizeof *c);
    if (!c) {
        if (cb) cb(NULL, ctx);
        return;
    }
    *c = (BusCall){ .h = h, .cb = cb, .ctx = ctx, .asking = 1, .next = h->calls };
    h->calls = c;
    cJSON *params = cJSON_CreateObject();
    if (key) cJSON_AddStringToObject(params, key, id);
    c->id = luna_call_obj(uri, params, 0, call_over, c);
    cJSON_Delete(params);
    c->asking = 0;
    if (c->over) free(c);
    else if (!c->id) call_over(NULL, c);
}

/* Why the TV said no, or NULL when it didn't */
static const char *refusal(const cJSON *answer)
{
    if (answer && !cJSON_IsFalse(js_get(answer, "returnValue"))) return NULL;
    const char *why = js_str(answer, "errorText");
    return *why ? why : "no answer";
}

static void run_job(WorkTask *task, void *arg)
{
    Job *j = arg;
    j->ran = run_exec_capture(j->argv[0], j->argv, 0, &j->out, &j->status) == 0;
    j->error = errno;
}

/* why: it never ran, or nobody waits for its end any more */
static void job_over(Job *j, const char *why)
{
    if (!j->h) return;
    Job **p = &j->h->jobs;
    while (*p && *p != j) p = &(*p)->next;
    if (*p) *p = j->next;
    j->h = NULL;
    if (why) { /* (its thread may still be at it: the rest of j isn't ours yet) */
        j->cb(0, why, j->ctx);
        return;
    }

    if (j->out) js_trim(j->out);
    int ok = j->ran && j->status == 0;
    StrBuf said;
    sb_init(&said);
    if (ok) sb_puts(&said, text(j->out));
    else if (!j->ran) sb_printf(&said, "spawn %s: %s", j->argv[0], strerror(j->error));
    else if (*text(j->out)) sb_puts(&said, j->out);
    else if (j->status == 127) sb_printf(&said, "spawn %s ENOENT", j->argv[0]);
    else {
        sb_puts(&said, "Command failed:");
        for (int i = 0; j->argv[i]; i++) sb_printf(&said, " %s", j->argv[i]);
    }
    j->cb(ok, text(said.data), j->ctx);
    sb_free(&said);
}

static void on_job_done(Loop *loop, void *arg, int cancelled)
{
    Job *j = arg;
    job_over(j, cancelled ? ENDING : NULL);
    for (int i = 0; j->argv[i]; i++) free(j->argv[i]);
    free(j->out);
    free(j);
}

/* Runs a command with up to three arguments */
static void run(Home *h, const char *cmd, const char *a, const char *b, const char *c, JobCb cb, void *ctx)
{
    const char *argv[] = { cmd, a, b, c };
    Job *j = h->closing ? NULL : calloc(1, sizeof *j);
    if (!j) {
        cb(0, h->closing ? ENDING : strerror(ENOMEM), ctx);
        return;
    }
    j->h = h;
    j->cb = cb;
    j->ctx = ctx;
    for (int i = 0; i < 4 && argv[i]; i++) j->argv[i] = strdup(argv[i]);
    j->next = h->jobs;
    h->jobs = j;
    if (!h->work) {
        run_job(NULL, j);
        on_job_done(h->loop, j, 0);
    } else if (!work_submit(h->work, run_job, on_job_done, j)) {
        job_over(j, "there's no thread to run it");
        on_job_done(h->loop, j, 1);
    }
}

static void on_later(Loop *loop, void *arg)
{
    Later *l = arg, **p = &l->h->laters;
    while (*p && *p != l) p = &(*p)->next;
    if (*p) *p = l->next;
    void (*fn)(void *) = l->fn;
    void *ctx = l->ctx;
    free(l);
    fn(ctx);
}

static void later(Home *h, int ms, void (*fn)(void *ctx), void *ctx)
{
    Later *l = h->closing ? NULL : calloc(1, sizeof *l);
    if (!l) return;
    *l = (Later){ .h = h, .fn = fn, .ctx = ctx, .next = h->laters };
    l->id = loop_timer_add(h->loop, ms, 0, on_later, l);
    h->laters = l;
}

static void stop_timer(Home *h, LoopTimerId *id)
{
    loop_timer_cancel(h->loop, *id);
    *id = 0;
}

/* Several can wait for one answer; each is called in the order it came */
static void wait_in(Waiter **list, YesNoCb cb, void *ctx)
{
    Waiter *w = calloc(1, sizeof *w);
    if (!w) {
        cb(0, ctx);
        return;
    }
    w->cb = cb;
    w->ctx = ctx;
    while (*list) list = &(*list)->next;
    *list = w;
}

static void call_waiters(Waiter **list, int yes)
{
    Waiter *w = *list;
    *list = NULL;
    while (w) {
        Waiter *next = w->next;
        w->cb(yes, w->ctx);
        free(w);
        w = next;
    }
}

/* What to call once a step of Home's is over, kept while it's under way */
typedef struct {
    Home *h;
    char *page; /* the start page it's about, if it's about one */
    StepCb cb;
    void *ctx;
} Step;

/* NULL when there's no memory for it: cb has been called then */
static Step *step(Home *h, StepCb cb, void *ctx)
{
    Step *s = malloc(sizeof *s);
    if (s) *s = (Step){ .h = h, .cb = cb, .ctx = ctx };
    else cb(0, problem_raw(strerror(ENOMEM)), ctx);
    return s;
}

static void step_over(Step *s, int ok, LangProblem *err)
{
    Step was = *s;
    free(s->page);
    free(s);
    was.cb(ok, err, was.ctx);
}

/* ------------------------------------------------------------------ the page that opens Home+, and the key filter's token */

int home_unoctal(const char *src, char *dst, size_t cap)
{
    if (!src || !dst || cap == 0) return -1;
    size_t j = 0;
    for (size_t i = 0; src[i] != '\0'; ) {
        if (j + 1 >= cap) { dst[j] = '\0'; return -1; }
        if (src[i] == '\\' &&
            src[i + 1] >= '0' && src[i + 1] <= '7' &&
            src[i + 2] >= '0' && src[i + 2] <= '7' &&
            src[i + 3] >= '0' && src[i + 3] <= '7') {
            int val = (src[i + 1] - '0') * 64 + (src[i + 2] - '0') * 8 + (src[i + 3] - '0');
            dst[j++] = (char)(unsigned char)val;
            i += 4;
        } else {
            dst[j++] = src[i++];
        }
    }
    dst[j] = '\0';
    return 0;
}

char *home_redirect_page(const char *target)
{
    cJSON *arr = cJSON_CreateArray();
    cJSON_AddItemToArray(arr, cJSON_CreateString(target ? target : HOME_NATIVE_ID));
    char *raw_ids = cJSON_PrintUnformatted(arr);
    cJSON_Delete(arr);
    if (!raw_ids) return NULL;

    StrBuf ids;
    sb_init(&ids);
    for (const char *p = raw_ids; *p; p++) { /* (no "</script>" from an id) */
        if (*p == '<') sb_puts(&ids, "\\u003c");
        else sb_putc(&ids, *p);
    }
    free(raw_ids);

    StrBuf page;
    sb_init(&page);
    sb_printf(&page,
        "<!doctype html><html><head><meta charset=\"utf-8\">\n"
        "<style>html,body{margin:0;width:100%%;height:100%%;background:#000}</style></head><body><script>\n"
        "// Home+ no-flash page: LG's home app now just opens Home+ (see the Home+ service).\n"
        "var ids = %s, bridges = [];\n"
        "function open(i) {\n"
        "  if (i >= ids.length) return;\n"
        "  var b = new PalmServiceBridge();\n"
        "  bridges.push(b);\n"
        "  b.onservicecallback = function (m) {\n"
        "    try { if (JSON.parse(m).returnValue === false) open(i + 1); } catch (e) { open(i + 1); }\n"
        "  };\n"
        "  b.call('luna://com.webos.applicationManager/launch', JSON.stringify({ id: ids[i] }));\n"
        "}\n"
        "open(0);\n"
        "document.addEventListener('webOSRelaunch', function () { open(0); });\n"
        "document.addEventListener('visibilitychange', function () { if (!document.hidden) open(0); });\n"
        "</script></body></html>",
        ids.data ? ids.data : "[]");
    sb_free(&ids);
    return sb_take(&page);
}

/* The key filter's own token (keyfilter.h), good for POST /api/key only. It's in the filter's file, which the compositor
 * reads as root. Kept beside config.json (root's alone), so a restart writes the same filter: one under a new name is a
 * change to the compositor's list, which rebuilds its filters (reload_guard.h). */
const char *home_key_token(Home *h)
{
    if (!h) return "";
    if (h->key_token[0]) return h->key_token;
    char *file = lang_fmt_dup("%s/key-token", cfg_dir(h)), *kept = file ? read_file_all(file, 0, NULL) : NULL;
    if (kept) {
        js_trim(kept);
        if (strlen(kept) == 48 && strspn(kept, "0123456789abcdef") == 48) memcpy(h->key_token, kept, 49);
        free(kept);
    }
    if (!h->key_token[0]) {
        if (random_hex(h->key_token, 24) < 0) h->key_token[0] = '\0';
        else if (!file || write_file_atomic(file, h->key_token, 48, 0600) < 0) log_msg("key filter: its token not kept: %s", strerror(errno));
    }
    free(file);
    return h->key_token;
}

/* ------------------------------------------------------------------ LG Input Hook's binds */

/* The number a key of an object is, where JavaScript puts such keys first (an array's index), or -1 */
static int64_t key_number(const char *key)
{
    size_t n = strlen(key);
    if (!n || n > 10 || strspn(key, "0123456789") != n || (n > 1 && key[0] == '0')) return -1;
    int64_t v = strtoll(key, NULL, 10);
    return v < 4294967295LL ? v : -1;
}

/* The one after `was` (NULL: the first), in the order JavaScript has them: an object's numbers first, by number */
static const cJSON *next_item(const cJSON *of, const cJSON *was)
{
    const cJSON *next = NULL, *c;
    if (!cJSON_IsObject(of)) return was ? was->next : of->child;
    int64_t last = was ? key_number(was->string) : -1;
    if (!was || last >= 0) {
        cJSON_ArrayForEach(c, of) {
            int64_t n = key_number(c->string);
            if (n > last && (!next || n < key_number(next->string))) next = c;
        }
        if (next) return next;
        was = NULL;
    }
    for (c = was ? was->next : of->child; c && key_number(c->string) >= 0; c = c->next) {
    }
    return c;
}

/* v as JSON.stringify(v, null, 2) has it: LG Input Hook's file stays as readable as it was */
static void put_json(StrBuf *out, const cJSON *v, int depth)
{
    if ((!cJSON_IsObject(v) && !cJSON_IsArray(v)) || !v->child) {
        char *plain = cJSON_PrintUnformatted(v);
        sb_puts(out, text(plain));
        free(plain);
        return;
    }
    int object = cJSON_IsObject(v);
    sb_putc(out, object ? '{' : '[');
    for (const cJSON *c = next_item(v, NULL), *first = c; c; c = next_item(v, c)) {
        sb_printf(out, "%s\n%*s", c == first ? "" : ",", 2 * depth + 2, "");
        if (object) {
            cJSON *key = cJSON_CreateStringReference(c->string);
            put_json(out, key, 0);
            sb_puts(out, ": ");
            cJSON_Delete(key);
        }
        put_json(out, c, depth + 1);
    }
    sb_printf(out, "\n%*s%c", 2 * depth, "", object ? '}' : ']');
}

/* LG Input Hook's binds ({} while it has none), the caller's to delete. NULL when the file can't be read or isn't JSON
 * (its app may be writing it, or a comma's astray): then it's left as it is, never written over with only Home+'s binds
 * in it. */
static cJSON *read_binds(Home *h)
{
    size_t len = 0;
    char *raw = read_file_all(h->at.binds, 0, &len), why[128] = "";
    if (!raw && errno == ENOENT) return cJSON_CreateObject();
    cJSON *binds = NULL;
    if (!raw) {
        snprintf(why, sizeof why, "%s", strerror(errno));
    } else {
        const char *end = raw;
        if (strncmp(raw, "\xEF\xBB\xBF", 3)) binds = cJSON_ParseWithOpts(raw, &end, 1); /* (no byte order mark in JSON) */
        if (!binds || strlen(raw) != len) snprintf(why, sizeof why, "it goes wrong at byte %d", (int)(end - raw));
        else if (!cJSON_IsObject(binds)) snprintf(why, sizeof why, "not an object of binds");
    }
    free(raw);
    if (*why) {
        cJSON_Delete(binds);
        if (strcmp(text(h->binds_bad), why)) log_msg("keybinds.json isn't valid JSON; leaving it alone: %s", why);
        set_text(&h->binds_bad, why);
        return NULL;
    }
    set_text(&h->binds_bad, NULL);
    for (cJSON *b = binds->child, *next; b; b = next) { /* a key that's there twice: the last one counts */
        next = b->next;
        const cJSON *again = next;
        while (again && strcmp(again->string, b->string)) again = again->next;
        if (again) cJSON_Delete(cJSON_DetachItemViaPointer(binds, b));
    }
    return binds;
}

/* The hook rereads the file whenever it changes, so it's written whole */
static int write_binds(const Home *h, const cJSON *binds, LangProblem **err)
{
    struct stat st;
    mode_t mode = stat(h->at.binds, &st) == 0 ? st.st_mode & 0777 : 0644;
    StrBuf out;
    sb_init(&out);
    put_json(&out, binds, 0);
    int ok = write_file_atomic(h->at.binds, text(out.data), out.len, mode) == 0;
    if (!ok) *err = sys_problem("cannot write keybinds.json");
    sb_free(&out);
    return ok;
}

/* The script Home+'s bind of a key runs, or NULL for a key that's never Home+'s */
static const char *key_script(const Home *h, const char *key)
{
    if (!strcmp(key, HOME_KEY_HOME)) return h->at.home_script;
    if (!strcmp(key, HOME_KEY_SETTINGS)) return h->at.settings_script;
    if (!strcmp(key, HOME_KEY_INPUT)) return h->at.input_script;
    return NULL;
}

/* The bind is {"action": "exec", "command": "sh <script>"} */
static int runs(const cJSON *bind, const char *script)
{
    const char *command = js_str(bind, "command");
    return !strcmp(js_str(bind, "action"), "exec") && !strncmp(command, "sh ", 3) && !strcmp(command + 3, script);
}

/* The binds Home+ turns into its own: the Home key's "Launch App: Home+", which LG Input Hook's app makes (Home+'s older
 * ids too), and the Settings key's from Home+ 0.11, which ran its script itself */
static int is_old_bind(const Home *h, const cJSON *bind, const char *key)
{
    if (!strcmp(key, HOME_KEY_SETTINGS)) return runs(bind, h->at.settings_key);
    if (strcmp(key, HOME_KEY_HOME) || strcmp(js_str(bind, "action"), "launch")) return 0;
    for (size_t i = 0; i < sizeof OUR_IDS / sizeof *OUR_IDS; i++) {
        if (!strcmp(js_str(bind, "id"), OUR_IDS[i])) return 1;
    }
    return 0;
}

/* A key's bind is Home+'s: the one Home+ makes there, or one it turns into that. Matched whole: a bind of the owner's
 * that only mentions Home+ stays theirs. */
static int is_our_bind(const Home *h, const cJSON *bind, const char *key)
{
    const char *script = key_script(h, key);
    return script && (runs(bind, script) || is_old_bind(h, bind, key));
}

static int any_is_ours(const Home *h, const cJSON *binds)
{
    const cJSON *b;
    cJSON_ArrayForEach(b, binds) {
        if (is_our_bind(h, b, b->string)) return 1;
    }
    return 0;
}

static cJSON *our_bind(const Home *h, const char *key)
{
    char *command = lang_fmt_dup("sh %s", key_script(h, key));
    cJSON *bind = cJSON_CreateObject();
    cJSON_AddStringToObject(bind, "action", "exec");
    cJSON_AddStringToObject(bind, "command", text(command));
    free(command);
    return bind;
}

/* Home+'s binds outlive it when it's removed without Remove Home+ (from the Homebrew Channel, say). So each runs a small
 * script beside LG Input Hook's binds, which outlives Home+ as they do: it hands the key to the service (homeplus_key.c),
 * and where that's gone, or isn't answering, does what the key does without it (Home, while Home+ is installed by a file
 * of its package, opens it: its folders can outlive it). The binds themselves are plain commands: LG Input Hook runs one
 * without a shell (on the C3, a bind starting with `[` or `{` did nothing). */
static int write_key_scripts(Home *h, LangProblem **err)
{
    const char *panel = home_lg_panels_are_apps(h) ? APPMGR "/launch '{\"id\"" : SYSUI "/launch '{\"appId\"";
    struct { const char *file; char *want; } scripts[] = {
        { h->at.home_script, lang_fmt_dup(
            "#!/bin/sh\n"
            "# Home+'s Home button, run by LG Input Hook: Home+, or LG's home screen once Home+ is gone.\n"
            "%s home 2>/dev/null && exit\n"
            "[ -f %s/appinfo.json ] && exec luna-send -n 1 " APPMGR "/launch '{\"id\":\"" HOME_NATIVE_ID "\"}'\n"
            "exec luna-send -n 1 " APPMGR "/launch '{\"id\":\"" HOME_LG_ID "\"}'\n", h->at.key_program, h->at.app) },
        { h->at.settings_script, lang_fmt_dup(
            "#!/bin/sh\n"
            "# Home+'s Settings button, run by LG Input Hook: Home+'s Control Center, or LG's Quick Settings once Home+ is gone.\n"
            "%s settings 2>/dev/null && exit\n"
            "exec luna-send -n 1 %s:\"" HOME_QUICK_SETTINGS "\"}'\n", h->at.key_program, panel) },
        { h->at.input_script, lang_fmt_dup(
            "#!/bin/sh\n"
            "# Home+'s Input button, run by LG Input Hook: Home+'s inputs, or LG's Input picker once Home+ is gone.\n"
            "%s input 2>/dev/null && exit\n"
            "exec luna-send -n 1 %s:\"" HOME_INPUT_PICKER "\"}'\n", h->at.key_program, panel) },
    };
    int ok = 1;
    for (size_t i = 0; i < sizeof scripts / sizeof *scripts; i++) {
        const char *want = text(scripts[i].want);
        char *had = read_file_all(scripts[i].file, 0, NULL);
        if (ok && strcmp(text(had), want) && write_file_atomic(scripts[i].file, want, strlen(want), 0755) < 0) { /* (a key's bind runs it: never half of one) */
            char *what = lang_fmt_dup("cannot write %s", scripts[i].file);
            *err = sys_problem(text(what));
            free(what);
            ok = 0;
        }
        free(had);
        free(scripts[i].want);
    }
    return ok;
}

/* LG Input Hook's bind for a key is Home+'s */
static int hook_has(Home *h, const char *key)
{
    cJSON *binds = read_binds(h);
    int ours = is_our_bind(h, js_get(binds, key), key);
    cJSON_Delete(binds);
    return ours;
}

static int drop_home_bind(Home *h, LangProblem **err)
{
    cJSON *binds = read_binds(h);
    if (!binds) {
        *err = problem_raw(tn("LG Input Hook's keybinds.json isn't valid JSON"));
        return 0;
    }
    int ok = 1;
    if (is_our_bind(h, js_get(binds, HOME_KEY_HOME), HOME_KEY_HOME)) {
        cJSON_DeleteItemFromObjectCaseSensitive(binds, HOME_KEY_HOME);
        ok = write_binds(h, binds, err);
    }
    cJSON_Delete(binds);
    return ok;
}

/* Home+'s binds go, other binds stay. *n: how many there were. */
static int drop_our_binds(Home *h, int *n, LangProblem **err)
{
    cJSON *binds = read_binds(h);
    if (!binds) {
        *err = problem_raw("keybinds.json isn't valid JSON: its binds were left alone");
        return 0;
    }
    *n = 0;
    for (cJSON *b = binds->child, *next; b; b = next) {
        next = b->next;
        if (!is_our_bind(h, b, b->string)) continue;
        cJSON_Delete(cJSON_DetachItemViaPointer(binds, b));
        ++*n;
    }
    int ok = !*n || write_binds(h, binds, err);
    cJSON_Delete(binds);
    return ok;
}

/* At start, and whenever the binds change, so a Home bind just made in LG Input Hook's app is upgraded at once (the hook
 * rereads the file by itself). Returns how many were. */
int home_upgrade_binds(Home *h)
{
    static const char *const KEYS[] = { HOME_KEY_SETTINGS, HOME_KEY_INPUT, HOME_KEY_HOME };
    cJSON *binds = read_binds(h);
    if (!binds) return 0; /* not JSON (being written, say): left alone */
    LangProblem *err = NULL;
    int n = 0;
    if (!any_is_ours(h, binds) || write_key_scripts(h, &err)) { /* (an update may change them) */
        cJSON *names = cJSON_CreateArray();
        for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++) {
            const char *key = KEYS[i];
            if (!is_old_bind(h, js_get(binds, key), key)) continue;
            if (!strcmp(key, HOME_KEY_HOME) && home_chooser_installed(h->chooser)) continue; /* the button is Home Chooser's: a bind made there for Home+ stays as it was made */
            js_set(binds, key, our_bind(h, key));
            cJSON_AddItemToArray(names, cJSON_CreateString(key));
            n++;
        }
        if (n && !write_binds(h, binds, &err)) n = 0;
        char *list = cJSON_PrintUnformatted(names);
        if (n) log_msg("LG Input Hook binds now work without Home+: %s", text(list));
        free(list);
        cJSON_Delete(names);
    }
    if (err) log_msg("LG Input Hook binds: %s", problem_message(err));
    problem_free(err);
    cJSON_Delete(binds);
    return n;
}

/* ------------------------------------------------------------------ LG Input Hook, when it isn't running */

/* Its binds do nothing until its service, as that starts, has loaded it into LG's own programs: once in a start-up of the
 * TV, and the mark says so. Its start-up script asks for that, and deletes itself for good when it's told no once (that
 * service isn't on the bus yet, say): then nothing takes the keys. So where a bind of Home+'s is there, Home+ asks too. */
#define HOOK_AFTER_S 60 /* into the TV's start-up: its own script goes first (on the C3 they run 25 to 35 s in) */
#define HOOK_TRIES 3    /* in a start-up, binds_retry_ms apart */

static int hook_loaded(const Home *h)
{
    return exists(h->at.hook_mark);
}

/* It's there to take keys. Its folder alone isn't it: that outlives it (loaded, so does the hook, till the TV restarts). */
static int hook_there(const Home *h)
{
    return exists(h->at.hook) && (hook_loaded(h) || exists(h->at.hook_service));
}

/* A bind of Home+'s does nothing, and asking the hook to start could change that */
static int hook_wanted(Home *h)
{
    if (h->hook_starting || h->hook_tries >= HOOK_TRIES || hook_loaded(h) || !exists(h->at.hook_service)) return 0;
    cJSON *binds = read_binds(h);
    int ours = any_is_ours(h, binds);
    cJSON_Delete(binds);
    return ours;
}

static void on_hook_timer(Loop *loop, void *arg);

static void look_again(Home *h)
{
    if (h->hook_timer || h->hook_tries >= HOOK_TRIES) return;
    h->hook_timer = loop_timer_add(h->loop, h->binds_retry_ms, 0, on_hook_timer, h);
}

static void on_hook_started(const cJSON *answer, void *arg)
{
    Home *h = arg;
    int loaded = hook_loaded(h); /* (its answer doesn't say: it's "Started." whenever its service runs) */
    h->hook_starting = 0;
    if (!h->closing && !h->uninstalling) { /* (Remove Home+ has deleted the history) */
        char *said = answer ? cJSON_PrintUnformatted(answer) : NULL;
        char *note = lang_fmt_dup("LG Input Hook wasn't running. Its start said %s, and it%s", said ? said : "nothing",
                                  loaded ? "'s loaded now" : " still isn't loaded");
        log_msg("%s", text(note));
        boot_history_note(h->boot_history, note); /* (a restart of the TV empties the log) */
        free(note);
        free(said);
        if (!loaded) look_again(h);
    }
    call_waiters(&h->hook_waiters, loaded);
}

/* The tries of the service before this one count too, as long as the TV hasn't restarted: that empties /tmp */
static void read_hook_tries(Home *h)
{
    size_t dots = 0;
    free(tmp_read(h->at.hook_tried, 64, &dots));
    h->hook_tries = (int)dots;
}

/* cb hears whether it's loaded then */
static void start_hook(Home *h, YesNoCb cb, void *ctx)
{
    if (cb) wait_in(&h->hook_waiters, cb, ctx);
    if (h->hook_starting) return;
    h->hook_starting = 1;
    if (h->hook_tries++ < HOOK_TRIES) (void)tmp_append(h->at.hook_tried, ".", 1, 0);
    ask(h, "luna://" HOOK_SERVICE "/start", NULL, NULL, on_hook_started, h);
}

static void on_hook_timer(Loop *loop, void *arg)
{
    Home *h = arg;
    h->hook_timer = 0;
    if (h->uninstalling || !hook_wanted(h)) return; /* (its own script has loaded it, say) */
    if (boot_history_script_ran(h->boot_history) != 0) {
        start_hook(h, NULL, NULL);
        return;
    }
    /* Homebrew Channel's failsafe mode, or its scripts are late: what they load may be why the start-up before didn't
     * finish, so the hook isn't loaded unasked either */
    if (!h->hook_tries++) {
        log_msg("LG Input Hook isn't running: Homebrew Channel has run no scripts in this start-up, so it's left alone");
    }
    look_again(h);
}

/* At start, and whenever the binds change */
static void look_at_hook(Home *h)
{
    if (h->hook_timer || !hook_wanted(h)) return;
    int64_t up = boot_history_uptime(h->boot_history), left = up < 0 ? HOOK_AFTER_S : HOOK_AFTER_S - up;
    h->hook_timer = loop_timer_add(h->loop, left > 0 ? (int)left * 1000 : 0, 0, on_hook_timer, h);
}

/* ------------------------------------------------------------------ the remote's keys, and who has them */

static const char *key_pref(const char *key)
{
    return !strcmp(key, HOME_KEY_INPUT) ? "inputKey" : "settingsKey";
}

/* The Settings and Input keys are Home+'s when its bind in LG Input Hook is, or config.json says so (kept there for the
 * key filter) */
static int key_on(Home *h, const char *key, const cJSON *cfg)
{
    return hook_has(h, key) || cJSON_IsTrue(js_get(cfg, key_pref(key)));
}

static int filter_takes(const Home *h, const char *key)
{
    return keyfilter_takes(h->keyfilter, !strcmp(key, HOME_KEY_INPUT) ? "input" : "settings");
}

/* webOS 26 (release 11) has another compositor: configd still has the list of JavaScript key filters, but none of them is
 * run (LG's are native now), its system UI manager says yes to a launch and shows nothing, Home+'s Control Center
 * neither, and LG's Quick Settings and Input picker are apps, which SAM opens. Seen on an LG G3 and a 43NU8E (issue 104). */
int home_lg_panels_are_apps(Home *h)
{
    return h && home_chooser_release(h->chooser) >= 11;
}

/* Home+'s key filter can be in the compositor's list: it has one that it runs, and it isn't Home Chooser's to keep */
static int keyfilter_usable(Home *h)
{
    return keyfilter_available(h->keyfilter) && !home_lg_panels_are_apps(h) && !home_chooser_owns_key_filters(h->chooser);
}

/* A key's button: LG Input Hook or Home+'s key filter is there to take the key, and it's Home+'s. It isn't on while neither
 * takes it: a change configd didn't take, or LG Input Hook not running, once Home+ has looked (before that its own
 * start-up script may be about to load it). Without LG's system UI manager (webOS 4) both keys stay LG's: nothing puts the
 * Control Center over another app there, and nothing would open LG's own in its place, so a key taken would do nothing. */
HomeKeyState home_key_state(Home *h, const char *key)
{
    HomeKeyState st = { 0, 0 };
    if (!h || !key) return st;
    int hook = hook_there(h);
    cJSON *cfg = read_cfg(h);
    st.available = (hook || keyfilter_usable(h)) && !reload_guard_missing(h->reload_guard);
    st.on = st.available && key_on(h, key, cfg) && ((hook && (hook_loaded(h) || !h->hook_tries)) || filter_takes(h, key));
    cJSON_Delete(cfg);
    return st;
}

HomeKeyState home_settings_key_state(Home *h)
{
    return home_key_state(h, HOME_KEY_SETTINGS);
}

/* Kept in cfg, which is written here; then apply_key_filter(). A key can be LG's again whatever is there. */
static int set_key_bind(Home *h, const char *key, int on, cJSON *cfg, LangProblem **err)
{
    int hook = hook_there(h);
    if (on && reload_guard_missing(h->reload_guard)) {
        *err = problem_raw(tn("This TV can’t show the Control Center over other apps, so its Settings and Input buttons stay LG’s."));
        return 0;
    }
    if (on && !hook && !keyfilter_usable(h)) {
        *err = problem_raw(tn("LG Input Hook isn't installed"));
        return 0;
    }
    /* its bind too: the hook takes the key before the compositor sees it (one that's gone may have left a bind there) */
    if (on ? hook : exists(h->at.hook)) {
        cJSON *binds = read_binds(h);
        if (!binds) {
            *err = problem_raw(tn("LG Input Hook's keybinds.json isn't valid JSON")); /* (Settings says so; the file stays as it is) */
            return 0;
        }
        int ok = !on || write_key_scripts(h, err);
        if (ok) {
            if (on) js_set(binds, key, our_bind(h, key));
            else if (is_our_bind(h, js_get(binds, key), key)) cJSON_DeleteItemFromObjectCaseSensitive(binds, key); /* someone else's bind stays */
            ok = write_binds(h, binds, err);
        }
        cJSON_Delete(binds);
        if (!ok) return 0;
    }
    js_set(cfg, key_pref(key), cJSON_CreateBool(on));
    if (!save_cfg(h, cfg, err)) return 0;
    log_msg("%s %s", !strcmp(key, HOME_KEY_INPUT) ? "input key:" : "settings key:", on ? "Home+" : "LG");
    return 1;
}

/* LG Input Hook takes a key before the compositor does, and what Home+'s binds of these two run can open nothing without
 * LG's system UI manager (webOS 4). So there they go, and only they: the Home key's opens Home+ on any TV. config.json
 * still says that the keys were Home+'s, and they come back should the TV say later that it has the manager after all. */
static void match_key_binds(Home *h)
{
    static const char *const KEYS[] = { HOME_KEY_SETTINGS, HOME_KEY_INPUT };
    int missing = reload_guard_missing(h->reload_guard), n = 0;
    if (!missing && !hook_there(h)) return;
    cJSON *binds = read_binds(h), *cfg = read_cfg(h);
    LangProblem *err = NULL;
    for (size_t i = 0; binds && i < sizeof KEYS / sizeof *KEYS; i++) {
        const cJSON *bind = js_get(binds, KEYS[i]);
        if (missing && is_our_bind(h, bind, KEYS[i])) cJSON_DeleteItemFromObjectCaseSensitive(binds, KEYS[i]);
        else if (!missing && !bind && cJSON_IsTrue(js_get(cfg, key_pref(KEYS[i])))) js_set(binds, KEYS[i], our_bind(h, KEYS[i]));
        else continue;
        n++;
    }
    if (n && (missing || write_key_scripts(h, &err)) && write_binds(h, binds, &err))
        log_msg("LG Input Hook binds of the settings and input keys: %s", missing ? "taken out, as they could open nothing" : "back");
    if (err) log_msg("LG Input Hook binds: %s", problem_message(err));
    problem_free(err);
    cJSON_Delete(cfg);
    cJSON_Delete(binds);
}

/* ------------------------------------------------------------------ what the Home button does */

/* "off", "watch", "redirect" (No Flash), "system" (the TV's default Home app is Home+) or "chooser": Home Chooser goes
 * before all of it, also when it comes during a trial. It may be a text of cfg's. */
const char *home_mode(const Home *h, const cJSON *cfg)
{
    if (!h) return "off";
    if (home_chooser_installed(h->chooser)) return "chooser";
    if (h->trial.mode) return h->trial.mode;
    const char *mode = js_str(cfg, "homeMode");
    if (cJSON_IsFalse(js_get(cfg, "homeOverride")) || (!js_yes(js_get(cfg, "homeAsked")) && !*mode)) return "off";
    if (js_yes(js_get(cfg, "defaultHomeEnabled"))) return "system";
    return *mode ? mode : "watch";
}

static int mode_is(const Home *h, const cJSON *cfg, const char *mode)
{
    return !strcmp(home_mode(h, cfg), mode);
}

/* The Home button isn't Home+'s to take: a fresh install, turned off, or Home Chooser's */
static int left_alone(const Home *h, const cJSON *cfg)
{
    return mode_is(h, cfg, "off") || mode_is(h, cfg, "chooser");
}

/* The launcher's welcome steps are done, or skipped. Home+ before them asked only about the Home button: answered there, it
 * counts as done, so an update doesn't welcome you again. */
int home_onboarded(const cJSON *cfg)
{
    const cJSON *done = js_get(cfg, "onboarded");
    return cJSON_IsBool(done) ? cJSON_IsTrue(done) : js_yes(js_get(cfg, "homeAsked"));
}

int home_is_uninstalling(const Home *h)
{
    return h && h->uninstalling;
}

int home_on_screen(const Home *h)
{
    return h && h->tv_on && !strcmp(text(h->last_foreground), HOME_NATIVE_ID);
}

const char *home_last_foreground(const Home *h)
{
    return h ? text(h->last_foreground) : "";
}

HomeChooser *home_get_chooser(Home *h)
{
    return h ? h->chooser : NULL;
}

/* ------------------------------------------------------------------ No Flash: another start page for LG's home */

/* The page LG's home app loads is bind-mounted (in memory only, nothing on disk changes) with a black page that opens
 * Home+ at once. A restart of the TV without the service, or another mode, gives LG's home back. */

typedef void (*PageCb)(const char *page, const char *why, void *ctx); /* page NULL: it can't be redirected, and why */

typedef struct {
    Home *h;
    PageCb cb;
    void *ctx;
} PageAsk;

/* folder/name without a "//", "." or ".." in it, as the mount tables name it. The caller frees it. */
static char *join_path(const char *folder, const char *name)
{
    char *raw = lang_fmt_dup("%s/%s", folder, name), *path = raw ? malloc(strlen(raw) + 2) : NULL;
    size_t len = 0;
    for (const char *p = raw; path && *p; p += *p == '/') {
        size_t n = strcspn(p, "/");
        if (n == 2 && !strncmp(p, "..", n)) {
            while (len && path[--len] != '/') {
            }
        } else if (n && !(n == 1 && *p == '.')) {
            path[len++] = '/';
            memcpy(path + len, p, n);
            len += n;
        }
        p += n;
    }
    if (path) path[len] = '\0';
    free(raw);
    return path;
}

static cJSON *read_json(const char *file)
{
    size_t len = 0;
    char *raw = read_file_all(file, 0, &len);
    cJSON *v = raw && strncmp(raw, "\xEF\xBB\xBF", 3) ? js_parse(raw, len) : NULL; /* (no byte order mark in JSON) */
    free(raw);
    return v;
}

static void on_lg_apps(const cJSON *answer, void *arg)
{
    PageAsk a = *(PageAsk *)arg;
    free(arg);
    if (a.h->closing) {
        a.cb(NULL, ENDING, a.ctx);
        return;
    }
    const cJSON *apps = js_get(answer, "apps"), *app;
    const char *folder = "";
    int listed = 0;
    cJSON_ArrayForEach(app, apps) {
        if (strcmp(js_str(app, "id"), HOME_LG_ID)) continue;
        folder = js_str(app, "folderPath");
        listed = 1;
        break;
    }
    if (!*folder) folder = "/usr/palm/applications/" HOME_LG_ID;

    char *file = join_path(folder, "appinfo.json"), *page = NULL, *why = NULL;
    cJSON *info = file ? read_json(file) : NULL;
    const char *type = js_str(info, "type"), *start = js_str(info, "main");
    a.h->lg_none = !listed && !info && cJSON_GetArraySize(apps) > 0;
    if (!info) why = lang_fmt_dup("no appinfo in %s", folder);
    else if (*type && strcmp(type, "web")) why = lang_fmt_dup("LG home is a %s app", type);
    else page = join_path(folder, *start ? start : "index.html");
    int there = page && exists(page);
    if (page && !there) why = lang_fmt_dup("missing %s", page);
    a.cb(there ? page : NULL, text(why), a.ctx);
    cJSON_Delete(info);
    free(file);
    free(page);
    free(why);
}

static void find_lg_page(Home *h, PageCb cb, void *ctx)
{
    PageAsk *a = malloc(sizeof *a);
    if (!a) {
        cb(NULL, strerror(ENOMEM), ctx);
        return;
    }
    *a = (PageAsk){ h, cb, ctx };
    ask(h, APPMGR "/listApps", NULL, NULL, on_lg_apps, a);
}

static void on_lg_page_known(const char *page, const char *why, void *arg)
{
    Home *h = arg;
    h->lg_checking = 0;
    h->lg_checked = 1;
    set_text(&h->lg_page, page);
    call_waiters(&h->lg_waiters, page != NULL);
}

/* Whether LG Home's page can be redirected, h->lg_page then: looked at once */
static void redirect_available(Home *h, YesNoCb cb, void *ctx)
{
    if (h->lg_checked || h->closing) {
        cb(h->lg_page != NULL, ctx);
        return;
    }
    wait_in(&h->lg_waiters, cb, ctx);
    if (h->lg_checking) return;
    h->lg_checking = 1;
    find_lg_page(h, on_lg_page_known, h);
}

/* In place: the page may be mounted already, from the run before, and another file put here wouldn't be the one on show */
static int write_in_place(const char *file, const char *page, LangProblem **err)
{
    int fd = open(file, O_WRONLY | O_CREAT | O_TRUNC | O_CLOEXEC, 0666);
    size_t len = strlen(page), done = 0;
    while (fd >= 0 && done < len) {
        ssize_t n = write(fd, page + done, len - done);
        if (n > 0) done += (size_t)n;
        else if (errno != EINTR) break;
    }
    int ok = fd >= 0 && done == len;
    if (!ok) *err = sys_problem(file);
    if (fd >= 0) close(fd);
    return ok;
}

static void on_redirect_shown(const cJSON *answer, void *arg)
{
    Step *s = arg;
    log_msg("no-flash mode on: %s", s->page);
    step_over(s, 1, NULL);
}

static void redirect_is_on(Step *s)
{
    set_text(&s->h->redirect_target, s->page);
    ask(s->h, APPMGR "/closeByAppId", "id", HOME_LG_ID, on_redirect_shown, s); /* LG's home loads the page as it next starts */
}

static void on_mounted(int ok, const char *said, void *arg)
{
    Step *s = arg;
    if (ok) {
        redirect_is_on(s);
        return;
    }
    log_msg("no-flash mount failed: %s", said);
    step_over(s, 0, NULL);
}

static void on_page_to_mount(const char *page, const char *why, void *arg)
{
    Step *s = arg;
    Home *h = s->h;
    if (!page) {
        log_msg("no-flash mode unavailable: %s", why);
        step_over(s, 0, NULL);
        return;
    }
    s->page = strdup(page);
    cJSON *cfg = read_cfg(h);
    char *ours = lang_fmt_dup("%s/home-redirect.html", cfg_dir(h)), *html = home_redirect_page(target_of(cfg));
    char *field = lang_fmt_dup(" %s ", page), *mounts = NULL;
    cJSON_Delete(cfg);
    LangProblem *err = NULL;
    if (!s->page || !ours || !html || !field) err = problem_raw(strerror(ENOMEM));
    else if (write_in_place(ours, html, &err) && !(mounts = read_file_all(h->at.mounts, 0, NULL))) err = sys_problem(h->at.mounts);
    if (!mounts) step_over(s, 0, err);
    else if (strstr(mounts, field)) redirect_is_on(s);
    else run(h, h->at.mount_bin, "--bind", ours, page, on_mounted, s);
    free(ours);
    free(html);
    free(field);
    free(mounts);
}

/* ok 0 and no err: it can't be redirected, which is said in the log */
static void mount_redirect(Home *h, StepCb cb, void *ctx)
{
    if (h->redirect_target) {
        cb(1, NULL, ctx);
        return;
    }
    Step *s = step(h, cb, ctx);
    if (s) find_lg_page(h, on_page_to_mount, s);
}

/* A redirect an earlier run of the service left: an update stops the service without unmounting it (a restart of the TV
 * drops it), and this run may not use No Flash (Home Chooser came meanwhile, say). It's Home+'s by the page it shows: in
 * /proc/self/mountinfo, the bind on top at LG Home's page has Home+'s home-redirect.html for its root (the path in its
 * file system). Anyone else's bind stays, and so does Home+'s under someone else's (umount takes the top one); others: is
 * there one of anybody's? */
static int left_redirect(const Home *h, int others)
{
    char *table = h->lg_page ? read_file_all(h->at.mountinfo, 0, NULL) : NULL, *lines = table, *line;
    int found = 0;
    /* "36 25 179:12 /lib/homeplus/home-redirect.html <LG Home's page> rw,relatime - ext4 /dev/... rw", in mount order */
    while (table && (line = strsep(&lines, "\n"))) {
        char *field[5] = { 0 };
        int n = 0;
        while (n < 5 && (field[n] = strsep(&line, " "))) n++;
        if (n < 5) continue;
        home_unoctal(field[4], field[4], strlen(field[4]) + 1);
        if (strcmp(field[4], h->lg_page)) continue;
        home_unoctal(field[3], field[3], strlen(field[3]) + 1);
        const char *name = strrchr(field[3], '/');
        found = others || !strcmp(name ? name + 1 : field[3], "home-redirect.html");
    }
    free(table);
    return found;
}

static void left_over(Home *h)
{
    h->left_running = 0;
    call_waiters(&h->left_waiters, 1);
}

static void on_left_closed(const cJSON *answer, void *arg)
{
    left_over(arg);
}

static void on_left_unmounted(int ok, const char *said, void *arg)
{
    Home *h = arg;
    if (!ok) {
        log_msg("no-flash: the redirect an earlier run left stays mounted: %s", said); /* (tried again at the next change) */
        left_over(h);
        return;
    }
    log_msg("no-flash: unmounted the redirect an earlier run left on %s", h->lg_page);
    ask(h, APPMGR "/closeByAppId", "id", HOME_LG_ID, on_left_closed, h); /* (its next start loads its own page) */
}

static void on_left_looked(int yes, void *arg)
{
    Home *h = arg;
    if (yes && !h->closing && left_redirect(h, 0)) run(h, h->at.umount_bin, h->lg_page, NULL, NULL, on_left_unmounted, h);
    else left_over(h);
}

/* One look at a time: at the start, Home Chooser's word and the start's own can come together (LG's app list can take
 * seconds then), and two looks would unmount twice */
static void unmount_left(Home *h, YesNoCb cb, void *ctx)
{
    wait_in(&h->left_waiters, cb, ctx);
    if (h->left_running) return;
    h->left_running = 1;
    redirect_available(h, on_left_looked, h);
}

static void on_left_gone(int yes, void *arg)
{
    step_over(arg, 1, NULL);
}

static void on_redirect_gone(const cJSON *answer, void *arg)
{
    step_over(arg, 1, NULL);
}

static void on_unmounted(int ok, const char *said, void *arg)
{
    Step *s = arg;
    if (!ok) {
        step_over(s, 0, problem("could not unmount LG Home redirect: %s", said));
        return;
    }
    log_msg("no-flash mode off");
    set_text(&s->h->redirect_target, NULL);
    ask(s->h, APPMGR "/closeByAppId", "id", HOME_LG_ID, on_redirect_gone, s);
}

static void unmount_redirect(Home *h, StepCb cb, void *ctx)
{
    Step *s = step(h, cb, ctx);
    if (!s) return;
    if (h->redirect_target) run(h, h->at.umount_bin, h->redirect_target, NULL, NULL, on_unmounted, s);
    else unmount_left(h, on_left_gone, s);
}

/* ------------------------------------------------------------------ the TV made to do what config.json says */

/* No Flash without the redirect is the key filter's: it takes the Home key where LG Home's page can't be redirected (the
 * C3's home is a native app), and with No Flash off too where LG's home is no app: nothing says then that it has come up.
 * It takes the Settings and Input keys while their buttons are Home+'s, and none in a list that's Home Chooser's: Home+'s
 * filter leaves that one. */
static void set_filter(Home *h, KeyFilterCb cb, void *ctx)
{
    cJSON *cfg = read_cfg(h);
    int ours = !home_lg_panels_are_apps(h) && !home_chooser_owns_key_filters(h->chooser);
    int home = ours && ((mode_is(h, cfg, "redirect") && !h->lg_page) || (mode_is(h, cfg, "watch") && h->lg_none));
    int keys = ours && !reload_guard_missing(h->reload_guard);
    int settings = keys && key_on(h, HOME_KEY_SETTINGS, cfg), input = keys && key_on(h, HOME_KEY_INPUT, cfg);
    cJSON_Delete(cfg);
    keyfilter_set(h->keyfilter, home, settings, input, cb, ctx);
}

typedef struct {
    Home *h;
    KeyFilterCb cb;
    void *ctx;
} FilterAsk;

static void on_filter_looked(int yes, void *arg)
{
    FilterAsk f = *(FilterAsk *)arg;
    free(arg);
    if (f.h->closing) f.cb(0, ENDING, f.ctx);
    else set_filter(f.h, f.cb, f.ctx); /* (config.json is read again: it was a while) */
}

/* Each time what the key filter takes may have changed. cb hears why, if the TV didn't take it. */
static void apply_key_filter(Home *h, KeyFilterCb cb, void *ctx)
{
    cJSON *cfg = read_cfg(h);
    int look = mode_is(h, cfg, "redirect") && !home_chooser_owns_key_filters(h->chooser);
    cJSON_Delete(cfg);
    FilterAsk *f = malloc(sizeof *f);
    if (!f) {
        cb(0, strerror(ENOMEM), ctx);
        return;
    }
    *f = (FilterAsk){ h, cb, ctx };
    if (look) redirect_available(h, on_filter_looked, f);
    else on_filter_looked(0, f);
}

static void apply_next(Home *h);

static void apply_over(Home *h, int ok, LangProblem *err)
{
    Apply *a = h->applies;
    h->applies = a->next;
    a->cb(ok, err, a->ctx);
    free(a);
    h->applying = 0;
    apply_next(h);
}

static void on_apply_filter(int ok, const char *why, void *arg)
{
    apply_over(arg, ok, ok ? NULL : problem("the TV didn't take Home+'s key filter: %s", why));
}

static void on_apply_mounted(int ok, LangProblem *err, void *arg)
{
    Home *h = arg;
    if (err) {
        apply_over(h, 0, err);
        return;
    }
    if (!ok) log_msg("no-flash unavailable; using watch mode");
    apply_key_filter(h, on_apply_filter, h);
}

static void on_apply_unmounted(int ok, LangProblem *err, void *arg)
{
    Home *h = arg;
    if (ok) apply_key_filter(h, on_apply_filter, h);
    else apply_over(h, 0, err);
}

static void on_apply_looked(int yes, void *arg)
{
    Home *h = arg;
    if (yes) mount_redirect(h, on_apply_mounted, h);
    else unmount_redirect(h, on_apply_unmounted, h);
}

static void apply_next(Home *h)
{
    if (h->applying || !h->applies) return;
    h->applying = 1;
    if (h->closing || h->uninstalling) {
        apply_over(h, !h->closing, h->closing ? problem_raw(ENDING) : NULL);
        return;
    }
    cJSON *cfg = read_cfg(h);
    int redirect = mode_is(h, cfg, "redirect");
    cJSON_Delete(cfg);
    if (redirect) redirect_available(h, on_apply_looked, h);
    else on_apply_looked(0, h);
}

/* The start, a trial and Home Chooser's coming can overlap: one at a time, in the order they're asked for, so nothing is
 * mounted while a change before it still lets go of the key, or the other way around */
void home_apply_mode(Home *h, DefaultHomeHookDone cb, void *ctx)
{
    Apply *a = malloc(sizeof *a), **p = &h->applies;
    if (!a) {
        cb(0, problem_raw(strerror(ENOMEM)), ctx);
        return;
    }
    *a = (Apply){ cb, ctx, NULL };
    while (*p) p = &(*p)->next;
    *p = a;
    apply_next(h);
}

/* ------------------------------------------------------------------ the Home button tried for a minute */

/* Until its owner keeps the change, config.json stays as it was: after a restart of the service, applying the mode takes
 * away what the trial left behind. The deadline runs on the monotonic clock: setting the TV's date, losing the launcher or
 * a late Keep must never make a trial permanent. */

static void clear_trial(Home *h)
{
    stop_timer(h, &h->trial.timer);
    memset(&h->trial, 0, sizeof h->trial);
}

static void restore_trial(Home *h, StepCb cb, void *ctx);

static void on_trial_put_back(int ok, LangProblem *err, void *ctx)
{
    if (!ok) log_msg("Home trial: %s", problem_message(err));
    problem_free(err);
}

static void restore_again(void *arg)
{
    Home *h = arg;
    cJSON *cfg = read_cfg(h);
    if (!h->uninstalling && !h->trial.mode && mode_is(h, cfg, "off")) restore_trial(h, on_trial_put_back, NULL);
    cJSON_Delete(cfg);
}

static void on_trial_undone(int ok, LangProblem *err, void *arg)
{
    Step *s = arg;
    if (!ok) later(s->h, 2000, restore_again, s->h); /* even a redirect that won't go for now mustn't strand the Home button */
    step_over(s, ok, err);
}

static void restore_trial(Home *h, StepCb cb, void *ctx)
{
    clear_trial(h);
    Step *s = step(h, cb, ctx);
    if (s) home_apply_mode(h, on_trial_undone, s);
}

static void on_trial_end(Loop *loop, void *arg)
{
    Home *h = arg;
    h->trial.timer = 0;
    restore_trial(h, on_trial_put_back, NULL);
}

static void renew_trial(Home *h)
{
    stop_timer(h, &h->trial.timer);
    h->trial.until = monotonic_ms() + h->trial_ms;
    h->trial.timer = loop_timer_add(h->loop, h->trial_ms, 0, on_trial_end, h);
}

/* ------------------------------------------------------------------ Home+ brought to the front */

static void on_taken_over(const cJSON *answer, void *arg)
{
    const char *why = refusal(answer);
    log_msg("home takeover%s %s", text(arg), why ? why : "ok");
    free(arg);
}

static void takeover(Home *h, const char *target, const char *why)
{
    if (h->uninstalling) return;
    int64_t now = clock_now_ms();
    if (!h->takeover_landed && now - h->last_takeover < 3000) return; /* it never came up after one moments ago: don't keep trying */
    h->last_takeover = now;
    h->takeover_landed = 0;
    ask(h, APPMGR "/launch", "id", target, on_taken_over, lang_fmt_dup("%s -> %s", why, target));
}

/* An app that webOS is opening and that isn't in front yet (LG Home aside), and how long it may still take; NULL: none */
static const char *on_its_way(const Home *h, int64_t *ms)
{
    const char *app = NULL;
    *ms = 0;
    for (const Stamp *s = h->coming; s; s = s->next) {
        int64_t left = s->up + h->coming_ms - monotonic_ms();
        if (left > *ms && !is_lg_home(s->app)) app = s->app, *ms = left;
    }
    return app;
}

static void start_look(void *arg);

/* The TV starts: it opens LG Home, and on webOS 6 to 9 Home Chooser puts the launcher that was chosen in its place, once it
 * has everything ready (20 to 27 s later on a C3). Where that's Home+, it opens over LG Home right away, the first time
 * that's in front, but not while an app is on its way there (picked in LG Home already, say). It's one try: should it fail,
 * Home Chooser opens Home+ when it's ready, as it would have. Nor while the TV isn't on: home_on_power_state() looks again.
 * When Home+ is first in front, whoever opened it, goes into the start-ups' history. */
static void starting(Home *h)
{
    if (!h->start_until || !h->tv_on) return;
    const char *front = text(h->last_foreground);
    if (monotonic_ms() >= h->start_until) {
        h->start_until = 0;
    } else if (!strcmp(front, HOME_NATIVE_ID)) {
        h->start_until = 0;
        boot_history_note(h->boot_history, "Home+ in front");
    } else if (!h->start_opened && is_lg_home(front) && home_chooser_opens_at_start(h->chooser, HOME_NATIVE_ID)) {
        int64_t ms;
        const char *app = on_its_way(h, &ms);
        if (!app) {
            h->start_opened = 1;
            takeover(h, HOME_NATIVE_ID, " (start-up)");
        } else { /* (it's looked at again once that one should be there: it may not come) */
            log_msg("start-up: %s is on its way to the front, so Home+ isn't opened now", app);
            later(h, (int)ms, start_look, h);
        }
    }
}

static void start_look(void *arg) { starting(arg); }

static int is_hdmi(const char *app)
{
    static const char HDMI[] = "com.webos.app.hdmi";
    const char *n = app + sizeof HDMI - 1;
    return !strncmp(app, HDMI, sizeof HDMI - 1) && *n && strspn(n, "0123456789") == strlen(n);
}

/* What a TV shows as it comes on, before anybody opened anything */
static int is_idle_app(const char *app)
{
    return !*app || is_lg_home(app) || !strcmp(app, "com.webos.app.livetv") || is_hdmi(app);
}

/* Home+ opens as the TV is turned on (a default Home app that starts with it) */
static int opens_with_tv(const cJSON *cfg)
{
    return cJSON_IsTrue(js_get(cfg, "defaultHomeEnabled")) && cJSON_IsTrue(js_get(cfg, "startupEnabled"));
}

void home_clear_wake(Home *h)
{
    if (!h) return;
    h->wake_generation++;
    h->wake_until = 0;
    h->wake_from_home = 0;
    h->wake_pending = 0;
    h->wake_direct = 0;
    set_text(&h->wake_input, NULL);
    set_text(&h->wake_timer_app, NULL);
    stop_timer(h, &h->wake_timer);
    stop_timer(h, &h->wake_look_timer);
    stop_timer(h, &h->wake_end_timer);
}

/* app is only what the TV woke into, so Home+ goes over it */
static int wake_fallback(const Home *h, const char *app, const cJSON *cfg)
{
    if (h->wake_from_home && !strcmp(app, "com.webos.app.livetv")) return 1;
    return opens_with_tv(cfg) && (is_lg_home(app) || (h->wake_direct && is_idle_app(app) &&
        (!is_hdmi(app) || !h->wake_input || !strcmp(app, h->wake_input))));
}

static void on_wake_timer(Loop *loop, void *arg)
{
    Home *h = arg;
    h->wake_timer = 0;
    if (!h->wake_until || !h->tv_on || strcmp(text(h->last_foreground), text(h->wake_timer_app))) return;
    cJSON *cfg = read_cfg(h);
    int take = wake_fallback(h, text(h->wake_timer_app), cfg) && !left_alone(h, cfg);
    home_clear_wake(h);
    if (take) takeover(h, target_of(cfg), " (power on)");
    cJSON_Delete(cfg);
}

static void home_after_wake(Home *h, const char *app)
{
    if (h->uninstalling || !h->wake_until || !h->tv_on) return;
    if (clock_now_ms() > h->wake_until || (is_hdmi(app) && h->wake_input && strcmp(h->wake_input, app))) {
        home_clear_wake(h);
        return;
    }
    if (is_hdmi(app)) set_text(&h->wake_input, app);
    cJSON *cfg = read_cfg(h);
    int home = !strcmp(app, target_of(cfg)), wait = (h->wake_pending && !home && is_idle_app(app)) || (!*app && !h->wake_direct);
    int take = !home && wake_fallback(h, app, cfg) && !left_alone(h, cfg);
    cJSON_Delete(cfg);
    if (wait) return;
    if (!take) {
        home_clear_wake(h);
        return;
    }
    if (h->wake_timer && !strcmp(text(h->last_foreground), app)) return;
    stop_timer(h, &h->wake_timer);
    set_text(&h->wake_timer_app, app);
    h->wake_timer = loop_timer_add(h->loop, 650, 0, on_wake_timer, h);
}

/* What's in front may be what the TV woke into: nothing says so again */
static void look_after_wake(Home *h)
{
    cJSON *cfg = read_cfg(h);
    int fallback = wake_fallback(h, text(h->last_foreground), cfg);
    cJSON_Delete(cfg);
    if (fallback) home_after_wake(h, text(h->last_foreground));
}

/* ---- Back to Home+ when an app quits. With no app in front, SAM's last-app handler brings up its idle app a second later
 * (settingsservice's lastAppHandlerPolicy "idleApp": configd's profile.idleApp, LG's home), and only then would the
 * takeover replace it: LG's home would show for a moment at every exit. Home+, waiting in the background, is launched as
 * soon as the app in front has quit and nothing's there, and SAM finds it in front when its second is up. Not for an app
 * sent to the background (LG's compositor brings back the app before it), nor when another app is on its way to the front
 * (50 ms are left for one to say so), nor for Home+ itself (closed, or being removed), nor while the TV isn't on. */

static Stamp *stamp_of(Stamp *list, const char *app)
{
    while (list && strcmp(list->app, app)) list = list->next;
    return list;
}

static void stamp(Stamp **list, const char *app)
{
    Stamp *s = stamp_of(*list, app);
    if (!s) {
        s = calloc(1, sizeof *s);
        if (!s || !(s->app = strdup(app))) {
            free(s);
            return;
        }
        s->next = *list;
        *list = s;
    }
    s->at = clock_now_ms();
    s->up = monotonic_ms();
}

static void unstamp(Stamp **list, const char *app)
{
    while (*list && strcmp((*list)->app, app)) list = &(*list)->next;
    Stamp *s = *list;
    if (!s) return;
    *list = s->next;
    free(s->app);
    free(s);
}

/* (SAM says that an app closed and that the screen has no app, in either order) */
static void home_after_quit(void *arg)
{
    Home *h = arg;
    int64_t now = clock_now_ms();
    if (!h->emptied_app || h->last_foreground || now - h->emptied_at > 900) return;
    const Stamp *closed = stamp_of(h->quit, h->emptied_app);
    if (!closed || now - closed->at >= 3000) return;
    cJSON *cfg = read_cfg(h);
    const char *target = target_of(cfg);
    int home = !strcmp(h->emptied_app, target);
    if (!home || h->tv_on) { /* (going to standby: whether Home+ was in front is still asked) */
        char *left = h->emptied_app, *why = lang_fmt_dup(" (%s quit)", left);
        h->emptied_app = NULL;
        int take = !h->uninstalling && !home && !is_home_app(cfg, left) && !left_alone(h, cfg) && !h->redirect_target && h->tv_on;
        for (const Stamp *s = h->coming; s; s = s->next) {
            if (strcmp(s->app, target) && now - s->at < h->coming_ms) take = 0; /* (it'll be in front) */
        }
        if (take) takeover(h, target, text(why));
        free(why);
        free(left);
    }
    cJSON_Delete(cfg);
}

static void check_home_after_quit(Home *h)
{
    cJSON *cfg = read_cfg(h);
    /* Home+ itself isn't launched again: its close is dealt with before a standby that's next could take it for the app in front */
    if (!strcmp(text(h->emptied_app), target_of(cfg))) home_after_quit(h);
    else later(h, 50, home_after_quit, h);
    cJSON_Delete(cfg);
}

void home_on_foreground(Home *h, const char *app_id)
{
    if (!h || h->uninstalling || !app_id || !*app_id) return;
    home_after_wake(h, app_id);
    if (!strcmp(app_id, text(h->last_foreground))) return;
    log_msg("foreground %s -> %s", h->last_foreground ? h->last_foreground : "-", app_id);
    set_text(&h->last_foreground, app_id);
    if (h->on_foreground_changed) h->on_foreground_changed(app_id, h->ctx);

    cJSON *cfg = read_cfg(h);
    const char *target = target_of(cfg);
    if (!strcmp(app_id, target)) h->takeover_landed = 1;
    /* the TV itself opens a default Home app, and the no-flash page opens Home+: LG's home opened then was asked for. That
     * page is com.webos.app.home's: a TV's other LG home (HOME_LG_NEW_ID) still shows its own. */
    int redirected = h->redirect_target && !strcmp(app_id, HOME_LG_ID);
    if (!js_yes(js_get(cfg, "defaultHomeEnabled")) && !left_alone(h, cfg) && is_home_app(cfg, app_id) && !redirected)
        takeover(h, target, "");
    cJSON_Delete(cfg);
    starting(h);
}

void home_on_no_foreground(Home *h)
{
    if (!h || !h->last_foreground) return;
    log_msg("foreground %s -> (none)", h->last_foreground);
    free(h->emptied_app);
    h->emptied_app = h->last_foreground;
    h->emptied_at = clock_now_ms();
    h->last_foreground = NULL;
    home_after_wake(h, "");
    check_home_after_quit(h);
}

void home_on_app_life_event(Home *h, const char *app_id, const char *event)
{
    if (!h || !app_id || !*app_id) return;
    event = text(event);
    if (h->on_app_life) h->on_app_life(app_id, event, h->ctx);
    if (!strcmp(event, "close") || !strcmp(event, "stop")) {
        stamp(&h->quit, app_id);
        if (!strcmp(app_id, text(h->emptied_app))) check_home_after_quit(h);
    }
    if (strcmp(event, "launch") && strcmp(event, "splash")) {
        unstamp(&h->coming, app_id);
        return;
    }
    stamp(&h->coming, app_id);
    /* Home+ on its way back (the Home button, a takeover): the launcher, which only checks for that every 100 ms while it's
     * hidden, hears it now */
    if (!strcmp(app_id, HOME_NATIVE_ID) && strcmp(text(h->last_foreground), HOME_NATIVE_ID) && h->on_emit) h->on_emit("wake", h->ctx);
}

static int is_standby(const char *state)
{
    return !strcmp(state, "Active Standby") || !strcmp(state, "Suspend") || !strcmp(state, "Power Off");
}

typedef struct {
    Home *h;
    int generation;
} WakeAsk;

static void on_power_on_home(int direct, void *arg)
{
    WakeAsk w = *(WakeAsk *)arg;
    free(arg);
    if (w.h->wake_generation != w.generation || !w.h->wake_until || !w.h->tv_on) return;
    w.h->wake_pending = 0;
    w.h->wake_direct = direct;
    look_after_wake(w.h);
}

static void on_wake_look(Loop *loop, void *arg)
{
    Home *h = arg;
    h->wake_look_timer = 0;
    look_after_wake(h);
}

static void on_wake_end(Loop *loop, void *arg)
{
    Home *h = arg;
    h->wake_end_timer = 0;
    home_clear_wake(h);
}

/* Some TVs wake straight into LG's home without looking for the default Home app */
static void tv_woke(Home *h)
{
    int from_home = h->home_before_standby;
    h->home_before_standby = 0;
    cJSON *cfg = read_cfg(h);
    int chooser = mode_is(h, cfg, "chooser"), starts = opens_with_tv(cfg);
    cJSON_Delete(cfg);
    if (chooser || (!from_home && !starts)) return; /* (with Home Chooser, what the TV wakes into is its to say) */
    h->wake_from_home = from_home;
    h->wake_until = clock_now_ms() + 5000;
    stop_timer(h, &h->wake_look_timer);
    stop_timer(h, &h->wake_end_timer);
    h->wake_look_timer = loop_timer_add(h->loop, 100, 0, on_wake_look, h);
    h->wake_end_timer = loop_timer_add(h->loop, 5000, 0, on_wake_end, h);
    WakeAsk *w = starts ? malloc(sizeof *w) : NULL;
    if (!w) return;
    *w = (WakeAsk){ h, h->wake_generation };
    h->wake_pending = 1;
    set_text(&h->wake_input, is_hdmi(text(h->last_foreground)) ? h->last_foreground : NULL);
    default_home_power_on_home(h->default_home, on_power_on_home, w);
}

void home_on_power_state(Home *h, const char *state, int processing)
{
    if (!h || !state || !*state) return;
    int was_on = h->tv_on, was_standby = is_standby(text(h->power_state));
    h->tv_on = !strcmp(state, "Active") && !processing; /* (not turning off, nor its screen) */
    if (was_on && !h->tv_on && h->power_state) h->power_generation++;
    if (is_standby(state) && !was_standby) {
        cJSON *cfg = read_cfg(h);
        const char *target = target_of(cfg);
        /* webOS may take the app off the screen just before it says standby */
        h->home_before_standby = !strcmp(text(h->last_foreground), target) ||
            (!h->last_foreground && !strcmp(text(h->emptied_app), target) && clock_now_ms() - h->emptied_at < 2000);
        cJSON_Delete(cfg);
        home_clear_wake(h);
        if (h->power_state) h->start_until = 0; /* turned off again: it isn't starting any more */
    }
    int woke = was_standby && h->tv_on && !h->uninstalling;
    if (woke) {
        log_msg("power wake %s -> Active", h->power_state);
        if (h->on_emit) h->on_emit("on", h->ctx);
    }
    if (strcmp(state, "Active") || !processing) set_text(&h->power_state, state);
    if (woke) tv_woke(h);
    if (!was_on && h->tv_on) starting(h);
}

/* ------------------------------------------------------------------ the boot script, and Homebrew Channel's elevation */

/* Once elevated, the service links the script in its package into Homebrew Channel's init.d, so Homebrew Channel elevates
 * and starts it again at every start-up of the TV. A link, not a copy (Homebrew Channel's rules): it goes with the
 * package, and run-parts skips the dead link. */
int home_install_boot_script(Home *h)
{
    if (!h || !as_root(h) || h->uninstalling) return 0;
    char *script = lang_fmt_dup("%s/init.d/50-homeplus", h->at.app);
    size_t len = strlen(text(script));
    char *have = script ? malloc(len + 1) : NULL;
    int linked = 0;
    if (!have) {
        log_msg("boot script failed: %s", strerror(ENOMEM));
    } else if (readlink(h->at.boot_script, have, len + 1) == (ssize_t)len && !memcmp(have, script, len)) {
        linked = 1;
    } else if (!exists(script)) {
        log_msg("boot script: no %s", script);
    } else if (mkdir_p(h->at.initd, 0755) < 0 || /* some ways of rooting never made it */
               (unlink(h->at.boot_script) < 0 && errno != ENOENT) || /* the copy Home+ 0.11 and older made */
               symlink(script, h->at.boot_script) < 0) {
        log_msg("boot script failed: %s", strerror(errno));
    } else {
        log_msg("boot script linked: %s -> %s", h->at.boot_script, script);
        linked = 1;
    }
    free(have);
    free(script);
    return linked;
}

int home_boot_script_exists(const Home *h)
{
    return h && exists(h->at.boot_script);
}

static int starts_with(const char *s, const char *start)
{
    return !strncmp(s, start, strlen(start));
}

/* What Homebrew Channel's elevation left for Home+'s older id, and for this one too if ours: files of its services in the
 * folders under /var/luna-service2-dev. Returns how many went. */
static int drop_elevation(const Home *h, int ours)
{
    int n = 0, ok = 1;
    DIR *root = opendir(h->at.elevation);
    for (struct dirent *d; ok && root && (d = readdir(root)); ) {
        if (!strcmp(d->d_name, ".") || !strcmp(d->d_name, "..")) continue;
        char *folder = lang_fmt_dup("%s/%s", h->at.elevation, d->d_name);
        struct stat st;
        DIR *files = NULL;
        ok = folder && stat(folder, &st) == 0 && (!S_ISDIR(st.st_mode) || (files = opendir(folder)));
        for (struct dirent *f; ok && files && (f = readdir(files)); ) {
            if (!starts_with(f->d_name, HOME_OLD_ID) && !(ours && starts_with(f->d_name, HOME_NATIVE_ID))) continue;
            char *file = lang_fmt_dup("%s/%s", folder, f->d_name);
            ok = file && (unlink(file) == 0 || errno == ENOENT);
            n += ok;
            free(file);
        }
        if (files) closedir(files);
        free(folder);
    }
    if (root) closedir(root);
    return n;
}

/* ------------------------------------------------------------------ LG's own panels */

/* One that comes up now was asked for: it's not the compositor's doing (reload_guard.h) */
void home_reload_guard_asked(Home *h, const char *app_id)
{
    if (h && app_id) reload_guard_asked(h->reload_guard, app_id);
}

void home_open(Home *h, LunaCallCb cb, void *ctx)
{
    /* (the launcher, which only checks for it every 100 ms while it's hidden, hears that it's on its way back) */
    if (strcmp(text(h->last_foreground), HOME_NATIVE_ID) && h->on_emit) h->on_emit("wake", h->ctx);
    ask(h, APPMGR "/launch", "id", HOME_NATIVE_ID, cb, ctx);
}

static void open_lg_panel(Home *h, const char *app_id, LunaCallCb cb, void *ctx)
{
    home_reload_guard_asked(h, app_id);
    if (home_lg_panels_are_apps(h)) ask(h, APPMGR "/launch", "id", app_id, cb, ctx);
    else ask(h, SYSUI "/launch", "appId", app_id, cb, ctx);
}

void home_quick_settings(Home *h, LunaCallCb cb, void *ctx)
{
    open_lg_panel(h, HOME_QUICK_SETTINGS, cb, ctx);
}

void home_input_picker(Home *h, LunaCallCb cb, void *ctx)
{
    open_lg_panel(h, HOME_INPUT_PICKER, cb, ctx);
}

/* ------------------------------------------------------------------ LG Input Hook's binds, watched */

static void on_filter_set(int ok, const char *why, void *ctx)
{
    /* (what the TV didn't take is in the log already) */
}

static void on_binds_settled(Loop *loop, void *arg)
{
    Home *h = arg;
    h->binds_timer = 0;
    if (h->uninstalling) return;
    home_upgrade_binds(h);
    if (reload_guard_missing(h->reload_guard)) match_key_binds(h); /* (LG Input Hook's app may have put them back) */
    apply_key_filter(h, on_filter_set, NULL); /* (a key's bind may have come or gone) */
    look_at_hook(h);
}

#ifdef __APPLE__
/* A Mac says when a folder's names change, but not when a file in it is written to: the binds are watched too */
static void watch_binds_file(Home *h)
{
    if (h->binds_file_fd >= 0) close(h->binds_file_fd);
    h->binds_file_fd = open(h->at.binds, O_EVTONLY | O_CLOEXEC);
    if (h->binds_file_fd < 0) return;
    struct kevent ev;
    EV_SET(&ev, (uintptr_t)h->binds_file_fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
           NOTE_WRITE | NOTE_DELETE | NOTE_RENAME | NOTE_ATTRIB | NOTE_EXTEND, 0, NULL);
    (void)kevent(h->binds_fd, &ev, 1, NULL, 0, NULL);
}
#endif

static void on_binds_event(Loop *loop, int fd, int events, void *arg)
{
    Home *h = arg;
#ifdef __linux__
    char buf[4096];
    while (read(fd, buf, sizeof buf) > 0) {
    }
#elif defined(__APPLE__)
    struct kevent evs[8];
    struct timespec none = { 0, 0 };
    while (kevent(fd, NULL, 0, evs, 8, &none) > 0) {
    }
    watch_binds_file(h);
#endif
    stop_timer(h, &h->binds_timer);
    h->binds_timer = loop_timer_add(h->loop, 500, 0, on_binds_settled, h);
}

/* An fd that can be read when something in LG Input Hook's folder changes, or -1: there's no such folder (yet) */
static int open_binds_watch(Home *h)
{
    int fd = -1;
#ifdef __linux__
    fd = inotify_init1(IN_NONBLOCK | IN_CLOEXEC);
    if (fd >= 0 && inotify_add_watch(fd, h->at.hook, IN_ATTRIB | IN_CREATE | IN_MODIFY | IN_DELETE | IN_DELETE_SELF |
                                     IN_MOVE_SELF | IN_MOVED_FROM | IN_MOVED_TO) < 0) {
        close(fd);
        fd = -1;
    }
#elif defined(__APPLE__)
    h->binds_dir_fd = open(h->at.hook, O_EVTONLY | O_CLOEXEC);
    if (h->binds_dir_fd < 0) return -1;
    struct kevent ev;
    EV_SET(&ev, (uintptr_t)h->binds_dir_fd, EVFILT_VNODE, EV_ADD | EV_CLEAR,
           NOTE_WRITE | NOTE_DELETE | NOTE_RENAME | NOTE_ATTRIB | NOTE_EXTEND, 0, NULL);
    fd = kqueue();
    if (fd >= 0) (void)fcntl(fd, F_SETFD, FD_CLOEXEC);
    if (fd >= 0 && kevent(fd, &ev, 1, NULL, 0, NULL) < 0) {
        close(fd);
        fd = -1;
    }
    if (fd < 0) {
        close(h->binds_dir_fd);
        h->binds_dir_fd = -1;
    }
#endif
    return fd;
}

/* LG Input Hook may be installed after the service started: looked for every minute */
static void watch_binds(Loop *loop, void *arg)
{
    Home *h = arg;
    h->binds_retry_timer = 0;
    if (h->uninstalling) return;
    h->binds_fd = open_binds_watch(h);
    if (h->binds_fd < 0) {
        h->binds_retry_timer = loop_timer_add(h->loop, h->binds_retry_ms, 0, watch_binds, h);
        return;
    }
    loop_add_fd(h->loop, h->binds_fd, LOOP_READ, on_binds_event, h);
#ifdef __APPLE__
    watch_binds_file(h);
#endif
    on_binds_settled(h->loop, h); /* (binds it may have come with) */
}

static void stop_watching_binds(Home *h)
{
    stop_timer(h, &h->binds_timer);
    stop_timer(h, &h->binds_retry_timer);
    if (h->binds_fd < 0) return;
    loop_del_fd(h->loop, h->binds_fd);
    close(h->binds_fd);
    h->binds_fd = -1;
#ifdef __APPLE__
    close(h->binds_dir_fd);
    if (h->binds_file_fd >= 0) close(h->binds_file_fd);
    h->binds_dir_fd = h->binds_file_fd = -1;
#endif
}

/* ------------------------------------------------------------------ GET /api/home */

typedef struct {
    Home *h;
    int look; /* No Flash is looked at: neither the TV's own default Home app nor Home Chooser rules it out */
    int available, piccap;
    cJSON *system;
    HomeJsonCb cb;
    void *ctx;
} StateAsk;

/* No Flash is on: LG Home's page is redirected, or the key filter takes the Home key */
static int no_flash_on(const Home *h)
{
    return h->redirect_target || keyfilter_takes(h->keyfilter, "home");
}

/* A trial of the Home button can start: nothing of Home+'s is on it. (Nor anybody's redirect on LG Home's page, which is
 * left_redirect()'s to say, once that page is known.) */
static int can_try(Home *h, const cJSON *cfg)
{
    return mode_is(h, cfg, "off") && !h->trial.mode && !js_yes(js_get(cfg, "defaultHomeEnabled")) &&
        !no_flash_on(h) && !hook_has(h, HOME_KEY_HOME);
}

static cJSON *key_json(HomeKeyState key)
{
    cJSON *o = cJSON_CreateObject();
    cJSON_AddBoolToObject(o, "available", key.available);
    cJSON_AddBoolToObject(o, "on", key.on);
    return o;
}

static void state_ready(int yes, void *arg)
{
    StateAsk a = *(StateAsk *)arg;
    Home *h = a.h;
    free(arg);
    cJSON *cfg = read_cfg(h), *o = cJSON_CreateObject();
    const char *mode = home_mode(h, cfg);
    int active = no_flash_on(h), chooser = !strcmp(mode, "chooser"), trial = !chooser && h->trial.mode && h->trial.until;
    int64_t rest = trial ? h->trial.until - monotonic_ms() : 0;
    cJSON_AddStringToObject(o, "mode", !strcmp(mode, "off") && active ? "redirect" : mode);
    cJSON_AddStringToObject(o, "trialId", trial ? h->trial.id : "");
    cJSON_AddNumberToObject(o, "trialSeconds", rest > 0 ? (double)((rest + 999) / 1000) : 0);
    cJSON_AddBoolToObject(o, "trialAvailable", h->lg_checked && can_try(h, cfg) && !left_redirect(h, 1));
    cJSON_AddBoolToObject(o, "noFlashActive", active);
    cJSON_AddBoolToObject(o, "noFlashAvailable", a.available && !chooser);
    cJSON_AddBoolToObject(o, "lgHomeApp", !h->lg_none);
    cJSON_AddItemToObject(o, "settingsKey", key_json(home_key_state(h, HOME_KEY_SETTINGS)));
    cJSON_AddItemToObject(o, "inputKey", key_json(home_key_state(h, HOME_KEY_INPUT)));
    cJSON_AddBoolToObject(o, "overlayAvailable", !reload_guard_missing(h->reload_guard));
    cJSON_AddBoolToObject(o, "piccap", a.piccap);
    const cJSON *v;
    cJSON_ArrayForEach(v, a.system) js_set(o, v->string, cJSON_Duplicate(v, 1));
    cJSON_Delete(a.system);
    cJSON_Delete(cfg);
    a.cb(1, o, NULL, a.ctx);
}

static void on_state_system(cJSON *system, void *arg)
{
    StateAsk *a = arg;
    if (!system || a->h->closing) {
        StateAsk was = *a;
        LangProblem *err = problem_raw(was.h->closing ? ENDING : strerror(ENOMEM));
        free(a);
        cJSON_Delete(system);
        was.cb(0, NULL, err, was.ctx);
        problem_free(err);
        return;
    }
    a->system = system;
    cJSON *cfg = read_cfg(a->h);
    int look = can_try(a->h, cfg);
    cJSON_Delete(cfg);
    if (look) redirect_available(a->h, state_ready, a);
    else state_ready(0, a);
}

static void on_state_piccap(int available, void *arg)
{
    StateAsk *a = arg;
    a->piccap = available;
    default_home_status(a->h->default_home, on_state_system, a);
}

static void on_state_page(int yes, void *arg)
{
    StateAsk *a = arg;
    Home *h = a->h;
    /* (not while LG Input Hook's Home bind, Home+'s, takes the key) */
    a->available = a->look && (yes || keyfilter_usable(h)) && !hook_has(h, HOME_KEY_HOME);
    if (h->probe_piccap) h->probe_piccap(on_state_piccap, a, h->ctx);
    else on_state_piccap(0, a);
}

/* What the TV can do is asked first: a slow one may outlast the trial's countdown */
void home_state(Home *h, HomeJsonCb cb, void *ctx)
{
    StateAsk *a = calloc(1, sizeof *a);
    if (!a) {
        cb(0, NULL, NULL, ctx);
        return;
    }
    cJSON *cfg = read_cfg(h);
    *a = (StateAsk){ .h = h, .cb = cb, .ctx = ctx, .look = !js_yes(js_get(cfg, "defaultHomeEnabled")) && !home_chooser_installed(h->chooser) };
    cJSON_Delete(cfg);
    if (a->look) redirect_available(h, on_state_page, a);
    else on_state_page(0, a);
}

/* ------------------------------------------------------------------ POST /api/home */

/* What Settings' Remote page changes: the Home button's mode, and the Settings and Input buttons. config.json is read
 * again after each wait, then changed and written at once: written as it was before, it would undo what was saved
 * meanwhile. */
typedef struct {
    Home *h;
    cJSON *body;
    cJSON *settings_was, *input_was; /* config.json's settingsKey and inputKey before, NULL for one it hasn't */
    LangProblem *why;                /* what went wrong, while it's being undone */
    HomeDoneCb cb;
    void *ctx;
} Change;

static void change_over(Change *c, int ok, const LangProblem *err)
{
    c->h->changing_home = 0;
    if (c->cb) c->cb(ok, err, c->ctx);
    cJSON_Delete(c->body);
    cJSON_Delete(c->settings_was);
    cJSON_Delete(c->input_was);
    problem_free(c->why);
    free(c);
}

/* Takes err over */
static void change_failed(Change *c, LangProblem *err)
{
    change_over(c, 0, err);
    problem_free(err);
}

static int save_pref(Home *h, const char *key, cJSON *value, LangProblem **err)
{
    cJSON *cfg = read_cfg(h);
    js_set(cfg, key, value);
    int ok = save_cfg(h, cfg, err);
    cJSON_Delete(cfg);
    return ok;
}

static void on_change_applied(int ok, LangProblem *err, void *arg)
{
    if (ok) change_over(arg, 1, NULL);
    else change_failed(arg, err);
}

static void on_change_unmounted(int ok, LangProblem *err, void *arg)
{
    Change *c = arg;
    if (ok) home_apply_mode(c->h, on_change_applied, c);
    else change_failed(c, err);
}

static void change_button(Change *c)
{
    Home *h = c->h;
    const cJSON *onboarded = js_get(c->body, "onboarded"), *given = js_get(c->body, "mode");
    const char *mode = js_str(c->body, "mode");
    int asked = js_yes(js_get(c->body, "asked")), off = !strcmp(mode, "off"), ok = 1;
    LangProblem *err = NULL;
    cJSON *cfg = read_cfg(h);
    if (cJSON_IsBool(onboarded)) js_set(cfg, "onboarded", cJSON_CreateBool(cJSON_IsTrue(onboarded))); /* false while the welcome steps are on, true once they're done or skipped */
    if (off) {
        ok = drop_home_bind(h, &err);
        js_set(cfg, "homeOverride", cJSON_CreateFalse());
    } else if (!strcmp(mode, "redirect") || !strcmp(mode, "watch")) {
        js_set(cfg, "homeMode", cJSON_CreateString(mode));
        js_set(cfg, "homeOverride", cJSON_CreateTrue());
    }
    if (asked) js_set(cfg, "homeAsked", cJSON_CreateTrue());
    if (ok && (given || asked || cJSON_IsBool(onboarded))) ok = save_cfg(h, cfg, &err);
    cJSON_Delete(cfg);
    if (!ok) change_failed(c, err);
    else if (given || asked) unmount_redirect(h, on_change_unmounted, c);
    else change_over(c, 1, NULL);
}

static void on_keys_undone(int ok, const char *why, void *arg)
{
    change_over(arg, 0, ((Change *)arg)->why);
}

static void put_back(cJSON *cfg, const char *key, cJSON **was)
{
    if (*was) js_set(cfg, key, *was);
    else cJSON_DeleteItemFromObjectCaseSensitive(cfg, key);
    *was = NULL;
}

/* Its bind stays either way: it's Home+'s key once the hook runs */
static void on_hook_for_keys(int loaded, void *arg)
{
    Change *c = arg;
    int ending = c->h->closing || c->h->uninstalling;
    if (loaded && !ending) change_button(c);
    else change_failed(c, problem_raw(ending ? ENDING : tn("LG Input Hook didn’t start. Open its app once.")));
}

/* The change turns on a key that nothing takes yet */
static int needs_hook(const Change *c)
{
    static const char *const KEYS[] = { HOME_KEY_SETTINGS, HOME_KEY_INPUT };
    if (!hook_there(c->h) || hook_loaded(c->h)) return 0;
    for (size_t i = 0; i < sizeof KEYS / sizeof *KEYS; i++) {
        if (cJSON_IsTrue(js_get(c->body, key_pref(KEYS[i]))) && !filter_takes(c->h, KEYS[i])) return 1;
    }
    return 0;
}

static void on_keys_applied(int ok, const char *why, void *arg)
{
    Change *c = arg;
    if (ok || hook_there(c->h)) {
        if (needs_hook(c)) start_hook(c->h, on_hook_for_keys, c);
        else change_button(c);
        return;
    }
    c->why = problem("the TV didn't take Home+'s key filter: %s", why); /* (Settings says so) */
    LangProblem *err = NULL;
    int ok_again = 1;
    if (!c->h->closing) { /* the key filter is all that catches them: as they were */
        cJSON *cfg = read_cfg(c->h);
        put_back(cfg, "settingsKey", &c->settings_was);
        put_back(cfg, "inputKey", &c->input_was);
        ok_again = save_cfg(c->h, cfg, &err);
        cJSON_Delete(cfg);
    }
    if (ok_again) apply_key_filter(c->h, on_keys_undone, c);
    else change_failed(c, err);
}

static void change_keys(Change *c)
{
    const cJSON *settings = js_get(c->body, "settingsKey"), *input = js_get(c->body, "inputKey");
    if (!cJSON_IsBool(settings) && !cJSON_IsBool(input)) {
        change_button(c);
        return;
    }
    LangProblem *err = NULL;
    cJSON *cfg = read_cfg(c->h);
    c->settings_was = cJSON_Duplicate(js_get(cfg, "settingsKey"), 1);
    c->input_was = cJSON_Duplicate(js_get(cfg, "inputKey"), 1);
    int ok = (!cJSON_IsBool(settings) || set_key_bind(c->h, HOME_KEY_SETTINGS, cJSON_IsTrue(settings), cfg, &err)) &&
             (!cJSON_IsBool(input) || set_key_bind(c->h, HOME_KEY_INPUT, cJSON_IsTrue(input), cfg, &err));
    cJSON_Delete(cfg);
    if (ok) apply_key_filter(c->h, on_keys_applied, c);
    else change_failed(c, err);
}

static void on_mode_free(int ok, const LangProblem *err, void *arg)
{
    if (ok) change_keys(arg);
    else change_over(arg, 0, err);
}

static void change_startup(Change *c)
{
    const cJSON *on = js_get(c->body, "startupEnabled");
    LangProblem *err = NULL;
    if (cJSON_IsBool(on) && !save_pref(c->h, "startupEnabled", cJSON_CreateBool(cJSON_IsTrue(on)), &err)) change_failed(c, err);
    else if (js_get(c->body, "mode")) default_home_set_enabled(c->h->default_home, 0, on_mode_free, c);
    else change_keys(c);
}

static void on_default_home_off(int ok, LangProblem *err, void *arg)
{
    if (ok) change_startup(arg);
    else change_failed(arg, err);
}

static void on_default_home_set(int ok, const LangProblem *err, void *arg)
{
    Change *c = arg;
    LangProblem *why = NULL;
    if (!ok) change_over(c, 0, err);
    else if (cJSON_IsTrue(js_get(c->body, "defaultHome"))) change_startup(c);
    else if (!drop_home_bind(c->h, &why) || !save_pref(c->h, "homeOverride", cJSON_CreateFalse(), &why)) change_failed(c, why);
    else home_apply_mode(c->h, on_default_home_off, c);
}

static void change_default_home(Change *c)
{
    const cJSON *on = js_get(c->body, "defaultHome");
    if (cJSON_IsBool(on)) default_home_set_enabled(c->h->default_home, cJSON_IsTrue(on), on_default_home_set, c);
    else change_startup(c);
}

static void on_chooser_asked(int ok, const LangProblem *err, void *arg)
{
    if (ok) change_default_home(arg);
    else change_over(arg, 0, err);
}

/* With Home Chooser, the Home button is asked of it (chooser: true) */
static void change_home(Change *c)
{
    cJSON *cfg = read_cfg(c->h);
    int chooser = mode_is(c->h, cfg, "chooser");
    cJSON_Delete(cfg);
    if (chooser && cJSON_IsTrue(js_get(c->body, "defaultHome")))
        change_failed(c, problem_raw(tn("Home Chooser sets what the Home button opens")));
    else if (cJSON_IsTrue(js_get(c->body, "chooser")))
        home_chooser_request(c->h->chooser, HOME_NATIVE_ID, on_chooser_asked, c); /* (it asks the owner "Use Home+ as Home?") */
    else
        change_default_home(c);
}

static void trial_gone(Change *c)
{
    change_failed(c, problem_raw(tn("This Home button check is no longer available.")));
}

static void on_trial_not_started(int ok, LangProblem *err, void *arg)
{
    if (ok) change_over(arg, 0, ((Change *)arg)->why);
    else change_failed(arg, err);
}

static void on_trial_applied(int ok, LangProblem *err, void *arg)
{
    Change *c = arg;
    if (!ok) {
        c->why = err;
        restore_trial(c->h, on_trial_not_started, c);
        return;
    }
    if (c->h->trial.mode) renew_trial(c->h); /* (Home Chooser may have come meanwhile) */
    change_over(c, 1, NULL);
}

static void on_trial_looked(int yes, void *arg)
{
    Change *c = arg;
    Home *h = c->h;
    if (left_redirect(h, 1) || home_chooser_installed(h->chooser) || h->uninstalling || h->closing || random_hex(h->trial.id, 16) < 0) {
        trial_gone(c);
        return;
    }
    h->trial.mode = !strcmp(js_str(c->body, "mode"), "watch") ? "watch" : "redirect";
    h->trial.welcome = cJSON_IsFalse(js_get(c->body, "onboarded"));
    home_apply_mode(h, on_trial_applied, c);
}

static void on_trial_late(int ok, LangProblem *err, void *arg)
{
    if (ok) trial_gone(arg);
    else change_failed(arg, err);
}

static void on_trial_for_chooser(int ok, LangProblem *err, void *arg)
{
    change_failed(arg, ok ? problem_raw(tn("Home Chooser sets what the Home button opens")) : err);
}

/* Only what was tried is written: what Settings saved meanwhile stays */
static int keep_trial(Home *h, LangProblem **err)
{
    cJSON *cfg = read_cfg(h);
    js_set(cfg, "homeMode", cJSON_CreateString(h->trial.mode));
    js_set(cfg, "homeAsked", cJSON_CreateTrue());
    js_set(cfg, "homeOverride", cJSON_CreateTrue());
    if (h->trial.welcome) js_set(cfg, "onboarded", cJSON_CreateFalse());
    int ok = save_cfg(h, cfg, err);
    cJSON_Delete(cfg);
    if (ok) clear_trial(h);
    return ok;
}

static void change_trial(Change *c)
{
    Home *h = c->h;
    const char *what = js_str(c->body, "trial"), *mode = js_str(c->body, "mode");
    int extend = !strcmp(what, "extend"), restore = !strcmp(what, "restore"), keep = !strcmp(what, "keep");
    LangProblem *err = NULL;
    if (home_chooser_installed(h->chooser)) {
        if (h->trial.mode) restore_trial(h, on_trial_for_chooser, c);
        else on_trial_for_chooser(1, NULL, c);
    } else if (!strcmp(what, "start")) {
        cJSON *cfg = read_cfg(h);
        int can = can_try(h, cfg) && (!strcmp(mode, "watch") || !strcmp(mode, "redirect"));
        cJSON_Delete(cfg);
        if (can) redirect_available(h, on_trial_looked, c);
        else trial_gone(c);
    } else if (!h->trial.mode || strcmp(js_str(c->body, "trialId"), h->trial.id) || (!extend && !restore && !keep)) {
        trial_gone(c);
    } else if (restore) {
        restore_trial(h, on_change_applied, c);
    } else if (monotonic_ms() >= h->trial.until) {
        restore_trial(h, on_trial_late, c);
    } else if (keep && !keep_trial(h, &err)) {
        change_failed(c, err);
    } else {
        if (extend) renew_trial(h);
        change_over(c, 1, NULL);
    }
}

/* One at a time: another is refused, not queued behind a check of the default Home app */
void home_set(Home *h, const cJSON *body, HomeDoneCb cb, void *ctx)
{
    const cJSON *trial = js_get(body, "trial");
    int busy = h->closing || h->changing_home || h->uninstalling || (h->trial.mode && !trial);
    Change *c = busy ? NULL : calloc(1, sizeof *c);
    if (!c) {
        LangProblem *err = problem_raw(busy ? tn("A Home change is already in progress") : strerror(ENOMEM));
        if (cb) cb(0, err, ctx);
        problem_free(err);
        return;
    }
    *c = (Change){ .h = h, .body = cJSON_Duplicate(body, 1), .cb = cb, .ctx = ctx };
    h->changing_home = 1;
    if (trial) change_trial(c);
    else change_home(c);
}

/* ------------------------------------------------------------------ the luna methods: setHomeOverride and startup */

typedef struct {
    Home *h;
    cJSON *asked, *cfg;
    HomeJsonCb cb;
    void *ctx;
} Override;

static void override_over(Override *o, cJSON *answer, const LangProblem *err)
{
    o->h->changing_home = 0;
    o->cb(answer != NULL, answer, err, o->ctx);
    cJSON_Delete(o->asked);
    cJSON_Delete(o->cfg);
    free(o);
}

static void on_override_applied(int ok, LangProblem *err, void *arg)
{
    Override *o = arg;
    cJSON *answer = NULL;
    if (ok) {
        const cJSON *apps = js_get(o->cfg, "homeApps");
        const char *lg[] = { HOME_LG_ID, HOME_LG_NEW_ID }, *target = js_str(o->cfg, "homeTarget");
        answer = cJSON_CreateObject();
        cJSON_AddTrueToObject(answer, "returnValue");
        cJSON_AddBoolToObject(answer, "enabled", !cJSON_IsFalse(js_get(o->cfg, "homeOverride")));
        cJSON_AddStringToObject(answer, "mode", home_mode(o->h, o->cfg));
        cJSON_AddItemToObject(answer, "homeApps", js_yes(apps) ? cJSON_Duplicate(apps, 1) : cJSON_CreateStringArray(lg, 2));
        cJSON_AddStringToObject(answer, "target", *target ? target : "auto");
        cJSON_AddStringToObject(answer, "lastForeground", text(o->h->last_foreground));
    }
    override_over(o, answer, err);
    problem_free(err);
}

static void on_override_unmounted(int ok, LangProblem *err, void *arg)
{
    Override *o = arg;
    if (ok) home_apply_mode(o->h, on_override_applied, o);
    else on_override_applied(0, err, o);
}

static void on_override_free(int free_now, const LangProblem *why, void *arg)
{
    Override *o = arg;
    if (!free_now) {
        override_over(o, NULL, why);
        return;
    }
    const cJSON *enabled = js_get(o->asked, "enabled"), *apps = js_get(o->asked, "homeApps"), *target = js_get(o->asked, "target"), *a;
    const char *mode = js_str(o->asked, "mode");
    LangProblem *err = NULL;
    o->cfg = read_cfg(o->h);
    int ok = !cJSON_IsFalse(enabled) || drop_home_bind(o->h, &err);
    if (cJSON_IsBool(enabled)) js_set(o->cfg, "homeOverride", cJSON_CreateBool(cJSON_IsTrue(enabled)));
    if (cJSON_IsArray(apps)) {
        cJSON *ids = cJSON_CreateArray();
        cJSON_ArrayForEach(a, apps) {
            char *plain = cJSON_IsString(a) ? strdup(a->valuestring) : cJSON_PrintUnformatted(a);
            cJSON_AddItemToArray(ids, cJSON_CreateString(text(plain)));
            free(plain);
        }
        js_set(o->cfg, "homeApps", ids);
    }
    if (cJSON_IsString(target)) {
        if (*target->valuestring) js_set(o->cfg, "homeTarget", cJSON_CreateString(target->valuestring));
        else cJSON_DeleteItemFromObjectCaseSensitive(o->cfg, "homeTarget");
    }
    if (!strcmp(mode, "redirect") || !strcmp(mode, "watch")) js_set(o->cfg, "homeMode", cJSON_CreateString(mode));
    if (ok && save_cfg(o->h, o->cfg, &err)) unmount_redirect(o->h, on_override_unmounted, o); /* the no-flash page has the target written in it: made again */
    else on_override_applied(0, err, o);
}

void home_set_override(Home *h, const cJSON *payload, HomeJsonCb cb, void *ctx)
{
    int busy = h->closing || h->changing_home || h->trial.mode || h->uninstalling;
    Override *o = busy ? NULL : calloc(1, sizeof *o);
    if (!o) {
        LangProblem *err = problem_raw(busy ? tr("A Home change is already in progress") : strerror(ENOMEM));
        cb(0, NULL, err, ctx);
        problem_free(err);
        return;
    }
    *o = (Override){ .h = h, .asked = cJSON_Duplicate(payload, 1), .cb = cb, .ctx = ctx };
    h->changing_home = 1;
    const char *mode = js_str(payload, "mode");
    if (cJSON_IsFalse(js_get(payload, "enabled")) || !strcmp(mode, "redirect") || !strcmp(mode, "watch"))
        default_home_set_enabled(h->default_home, 0, on_override_free, o);
    else
        on_override_free(1, NULL, o);
}

typedef struct {
    HomeJsonCb cb;
    void *ctx;
} StartupAsk;

static void on_startup(int ok, int launched, const LangProblem *err, void *arg)
{
    StartupAsk a = *(StartupAsk *)arg;
    free(arg);
    cJSON *answer = NULL;
    if (ok) {
        answer = cJSON_CreateObject();
        cJSON_AddTrueToObject(answer, "returnValue");
        cJSON_AddBoolToObject(answer, "launched", launched);
    }
    a.cb(ok, answer, err, a.ctx);
}

/* The boot script's, once a start-up. "launched" in the answer: webOS has been asked to open Home+. With Home Chooser that may
 * still come (starting()): the TV opens what it would, and Home+ goes over LG Home only where Home Chooser would have it there. */
void home_startup(Home *h, HomeJsonCb cb, void *ctx)
{
    StartupAsk *a = malloc(sizeof *a);
    if (!a) {
        cb(0, NULL, NULL, ctx);
        return;
    }
    *a = (StartupAsk){ cb, ctx };
    if (as_root(h)) {
        h->start_until = monotonic_ms() + h->start_ms;
        h->start_opened = 0;
        starting(h); /* (what's in front may be known already) */
        if (h->on_emit) h->on_emit("on", h->ctx);
    }
    if (home_chooser_installed(h->chooser)) on_startup(1, h->start_opened, NULL, a);
    else default_home_startup(h->default_home, on_startup, a);
}

static void on_method_done(int ok, cJSON *answer, const LangProblem *err, void *arg)
{
    if (ok) luna_reply_obj(arg, answer);
    else luna_reply_fail(arg, problem_message(err));
    cJSON_Delete(answer);
}

static void startup_method(LunaReq *req, const cJSON *payload, void *arg)
{
    home_startup(arg, on_method_done, req);
}

static void set_home_override_method(LunaReq *req, const cJSON *payload, void *arg)
{
    home_set_override(arg, payload, on_method_done, req);
}

void home_register_luna(Home *h)
{
    if (!h) return;
    luna_register("startup", 1, startup_method, h);
    luna_register("setHomeOverride", 1, set_home_override_method, h);
}

/* ------------------------------------------------------------------ Remove Home+ */

/* What Home+ set up on the TV is undone, then the package goes. That stops this service, so it's last, after the answer. */
typedef struct {
    Home *h;
    cJSON *steps;
    HomeJsonCb cb;
    void *ctx;
} Uninstall;

static void on_scanned(int ok, const char *said, void *arg)
{
    log_msg("uninstall: cleaned up leftover elevation files: %d", ((Home *)arg)->elevation_left);
}

static void wait_for_removal(void *arg)
{
    Home *h = arg;
    char *manifest = lang_fmt_dup("%s/appinfo.json", h->at.app);
    int there = !manifest || exists(manifest);
    free(manifest);
    if (there) {
        if (monotonic_ms() < h->uninstall_until) later(h, h->uninstall_poll_ms, wait_for_removal, h);
        return;
    }
    h->elevation_left = drop_elevation(h, 1);
    if (h->elevation_left) run(h, h->at.ls_control_bin, "scan-services", NULL, NULL, on_scanned, h);
}

static void on_removing(const cJSON *answer, void *arg)
{
    Home *h = arg;
    const char *why = refusal(answer);
    log_msg("uninstall: remove package %s", why ? why : "requested");
    if (why) return;
    h->uninstall_until = monotonic_ms() + h->uninstall_wait_ms;
    wait_for_removal(h);
}

static int panel_installed(Home *h)
{
    char *manifest = lang_fmt_dup("%s/../" PANEL_ID "/appinfo.json", h->at.app);
    int there = manifest && exists(manifest);
    free(manifest);
    return there;
}

static void remove_home(void *arg)
{
    Home *h = arg;
    if (panel_installed(h) && monotonic_ms() < h->uninstall_until) { /* (one removal at a time) */
        later(h, h->uninstall_poll_ms, remove_home, h);
        return;
    }
    /* the package goes while the service is still elevated: without its elevation files it may no longer ask for this */
    ask(arg, "luna://com.webos.appInstallService/dev/remove", "id", HOME_NATIVE_ID, on_removing, arg);
}

static void on_removing_panel(const cJSON *answer, void *arg)
{
    const char *why = refusal(answer);
    log_msg("uninstall: remove the panel's window %s", why ? why : "requested");
    if (why) ((Home *)arg)->uninstall_until = 0;
    remove_home(arg);
}

static void on_launcher_closed(const cJSON *answer, void *arg)
{
    Home *h = arg;
    h->uninstall_until = monotonic_ms() + PANEL_REMOVAL_MS;
    if (panel_installed(h)) ask(h, "luna://com.webos.appInstallService/dev/remove", "id", PANEL_ID, on_removing_panel, h); /* (webOS 26's) */
    else remove_home(h);
}

static void on_lg_home_open(const cJSON *answer, void *arg)
{
    ask(arg, APPMGR "/closeByAppId", "id", HOME_NATIVE_ID, on_launcher_closed, arg);
}

static void finish_uninstall(void *arg)
{
    Home *h = arg;
    if (!strcmp(text(h->last_foreground), HOME_NATIVE_ID)) ask(h, APPMGR "/launch", "id", HOME_LG_ID, on_lg_home_open, h);
    else on_lg_home_open(NULL, h);
}

/* How a step went: value, or err's words (it's freed) */
static void note_step(cJSON *steps, const char *name, cJSON *value, LangProblem *err)
{
    if (err) {
        cJSON_Delete(value);
        value = cJSON_CreateString(problem_message(err));
    }
    cJSON_AddItemToObject(steps, name, value);
    problem_free(err);
}

static void uninstall_over(Uninstall *u, int ok, const LangProblem *err)
{
    if (!ok) {
        cJSON_Delete(u->steps);
        u->steps = NULL;
    }
    u->cb(ok, u->steps, err, u->ctx);
    free(u);
}

static void on_uninstall_filter(int ok, const char *why, void *arg)
{
    Uninstall *u = arg;
    Home *h = u->h;
    LangProblem *err = NULL;
    if (h->closing) {
        err = problem_raw(ENDING);
        uninstall_over(u, 0, err);
        problem_free(err);
        return;
    }
    note_step(u->steps, "keyFilter", cJSON_CreateTrue(), ok ? NULL : problem_raw(why)); /* (out of the compositor's list: a restart would do it too) */

    remove_files((char *[]){ h->at.boot_script, h->at.boot_log, h->at.boot_log_before, h->at.boots_log }, 4, &err);
    note_step(u->steps, "bootScript", cJSON_CreateTrue(), err);

    int binds = 0;
    err = NULL;
    if (drop_our_binds(h, &binds, &err)) /* (binds left alone keep their scripts: they may run one) */
        remove_files((char *[]){ h->at.home_script, h->at.settings_script, h->at.input_script }, 3, &err);
    note_step(u->steps, "inputhookBinds", cJSON_CreateNumber(binds), err);

    err = rm_rf(cfg_dir(h)) == 0 ? NULL : sys_problem(cfg_dir(h));
    note_step(u->steps, "settings", cJSON_CreateTrue(), err);
    cJSON_AddNumberToObject(u->steps, "elevationFiles", drop_elevation(h, 0)); /* (this version's stay until the package has gone) */

    char *steps = cJSON_PrintUnformatted(u->steps);
    log_msg("uninstall: %s", text(steps));
    free(steps);
    later(h, h->uninstall_delay_ms, finish_uninstall, h);
    uninstall_over(u, 1, NULL);
}

static void on_uninstall_unmounted(int ok, LangProblem *err, void *arg)
{
    problem_free(err);
    keyfilter_remove(((Uninstall *)arg)->h->keyfilter, on_uninstall_filter, arg);
}

/* What starts by itself, or runs all along */
static void stop_background(Home *h)
{
    stop_timer(h, &h->home_mode_timer);
    stop_timer(h, &h->boot_script_timer);
    stop_timer(h, &h->hook_timer);
    stop_watching_binds(h);
}

static void on_uninstall_applied(int ok, LangProblem *err, void *arg)
{
    Uninstall *u = arg;
    problem_free(err);
    home_clear_wake(u->h);
    stop_background(u->h);
    if (u->h->on_stop_overlay) u->h->on_stop_overlay(u->h->ctx);
    unmount_redirect(u->h, on_uninstall_unmounted, u);
}

static void on_uninstall_default_home(int ok, const LangProblem *err, void *arg)
{
    Uninstall *u = arg;
    if (!ok) { /* what Home was before couldn't be put back: going on would strand the Home button */
        uninstall_over(u, 0, err);
        return;
    }
    cJSON_AddTrueToObject(u->steps, "defaultHome");
    u->h->uninstalling = 1;
    clear_trial(u->h);
    home_apply_mode(u->h, on_uninstall_applied, u); /* (once those under way are over) */
}

void home_uninstall(Home *h, HomeJsonCb cb, void *ctx)
{
    Uninstall *u = malloc(sizeof *u);
    if (!u) {
        cb(0, NULL, NULL, ctx);
        return;
    }
    *u = (Uninstall){ h, cJSON_CreateObject(), cb, ctx };
    default_home_remove(h->default_home, on_uninstall_default_home, u);
}

/* ------------------------------------------------------------------ what webOS says as it happens */

static void watch(void *arg);

static void on_watch_end(void *arg)
{
    Watch *w = arg;
    w->id = 0;
    if (!w->quiet) log_msg("%s subscription cancelled; retrying", w->name);
    later(w->h, 3000, watch, w);
}

static void watch(void *arg)
{
    Watch *w = arg;
    w->id = luna_subscribe(w->uri, "{\"subscribe\":true}", w->on_msg, on_watch_end, w);
    if (w->id) {
        if (w->on_start) w->on_start(w->h->ctx);
        return;
    }
    log_msg("%s watch failed", w->name);
    later(w->h, 10000, watch, w);
}

static void on_life(const cJSON *m, void *arg)
{
    if (!strcmp(js_str(m, "appId"), PANEL_ID)) return; /* (Home+'s own window over an app, webOS 26) */
    home_on_app_life_event(((Watch *)arg)->h, js_str(m, "appId"), js_str(m, "event"));
}

static void on_power(const cJSON *m, void *arg)
{
    home_on_power_state(((Watch *)arg)->h, js_str(m, "state"), js_yes(js_get(m, "processing")));
}

static void on_front(const cJSON *m, void *arg)
{
    Home *h = ((Watch *)arg)->h;
    const cJSON *app = js_get(m, "appId"), *info = js_get(m, "foregroundAppInfo");
    const char *id = js_str(m, "appId");
    const cJSON *i, *first = NULL;
    int panel = !strcmp(id, PANEL_ID);
    cJSON_ArrayForEach(i, info) {
        if (!strcmp(js_str(i, "appId"), PANEL_ID)) panel = 1;
        else if (!first) first = i;
    }
    if (panel) { /* Home+'s own window is over an app (webOS 26): that one is still in front */
        if (!strcmp(id, PANEL_ID)) id = "";
        if (!*id) id = js_str(first, "appId");
        if (*id) home_on_foreground(h, id);
        return;
    }
    if ((cJSON_IsString(app) && !*id) || (cJSON_IsArray(info) && !info->child)) home_on_no_foreground(h); /* (one may have quit) */
    else home_on_foreground(h, *id || !cJSON_IsArray(info) ? id : js_str(first, "appId"));
}

/* ------------------------------------------------------------------ Home Chooser, the default Home app, the key filter */

static void on_chooser_applied(int ok, LangProblem *err, void *arg)
{
    if (!ok) log_msg("Home Chooser: %s", problem_message(err));
    problem_free(err);
}

static void on_chooser_default_home(int ok, const LangProblem *err, void *arg)
{
    if (!ok) log_msg("Home Chooser: default Home: %s", problem_message(err));
    home_apply_mode(arg, on_chooser_applied, NULL);
}

/* Installed beside Home+: what Home+ did to the Home button is undone (its LG Input Hook bind, the default Home app, No
 * Flash, its key filter in Home Chooser's list), and its own takeovers stop. Once it's removed, Home+ does again what it's
 * set to. */
static void on_chooser_change(int installed, void *arg)
{
    Home *h = arg;
    if (h->uninstalling) return;
    int system = 0;
    if (installed) {
        LangProblem *err = NULL;
        clear_trial(h);
        if (!drop_home_bind(h, &err)) log_msg("Home Chooser: LG Input Hook binds: %s", problem_message(err));
        problem_free(err);
        cJSON *cfg = read_cfg(h);
        system = js_yes(js_get(cfg, "defaultHomeEnabled"));
        cJSON_Delete(cfg);
    }
    if (system) default_home_set_enabled(h->default_home, 0, on_chooser_default_home, h);
    else home_apply_mode(h, on_chooser_applied, NULL);
}

static void power_now(int *on, int *generation, void *arg)
{
    Home *h = arg;
    *on = h->tv_on;
    *generation = h->power_generation;
}

static void on_suspend_filter(int ok, const char *why, void *arg)
{
    step_over(arg, 1, NULL);
}

static void on_suspend_unmounted(int ok, LangProblem *err, void *arg)
{
    Step *s = arg;
    if (ok) apply_key_filter(s->h, on_suspend_filter, s);
    else step_over(s, 0, err);
}

/* Home+ leaves the Home button to the TV, which opens Home+ for it */
static void suspend(DefaultHomeHookDone done, void *dctx, void *arg)
{
    Home *h = arg;
    LangProblem *err = NULL;
    if (h->closing || !save_pref(h, "homeOverride", cJSON_CreateFalse(), &err)) {
        done(0, h->closing ? problem_raw(ENDING) : err, dctx);
        return;
    }
    Step *s = step(h, done, dctx);
    if (s) unmount_redirect(h, on_suspend_unmounted, s);
}

static void resume(DefaultHomeHookDone done, void *dctx, void *arg)
{
    home_apply_mode(arg, done, dctx);
}

static cJSON *read_cfg_for(void *arg)
{
    return read_cfg(arg);
}

static int write_cfg_for(const cJSON *cfg, void *arg)
{
    const Home *h = arg;
    return h->write_config_fn ? h->write_config_fn(cfg, h->ctx) : config_write(cfg);
}

static const char *cfg_file_for(void *arg)
{
    const Home *h = arg;
    return h->config_path_fn ? h->config_path_fn(h->ctx) : config_file_path();
}

static int as_root_for(void *arg)
{
    return as_root(arg);
}

static const char *cfg_dir_for(void *arg)
{
    return cfg_dir(arg);
}

static const char *key_token_for(void *arg)
{
    return home_key_token(arg);
}

static const char *lg_home_for(void *arg)
{
    return ((Home *)arg)->lg_none ? NULL : HOME_LG_ID;
}

static void on_filters_rebuilt(const char *what, void *arg)
{
    reload_guard_rebuilt(((Home *)arg)->reload_guard, what);
}

static void on_keys_refiltered(int ok, const char *why, void *arg)
{
    if (!ok) log_msg("settings and input keys: %s", why);
}

/* Whether this TV has LG's system UI manager, said as the service starts: the two keys are taken, or let go of, to match */
static void on_system_ui_known(void *arg)
{
    Home *h = arg;
    if (h->closing || h->uninstalling) return;
    if (reload_guard_missing(h->reload_guard)) log_msg("settings and input keys: LG's, as this TV can't show the Control Center over other apps");
    cJSON *cfg = read_cfg(h);
    int wanted = key_on(h, HOME_KEY_SETTINGS, cfg) || key_on(h, HOME_KEY_INPUT, cfg);
    cJSON_Delete(cfg);
    match_key_binds(h);
    if (wanted) apply_key_filter(h, on_keys_refiltered, h);
}

/* ------------------------------------------------------------------ its start and its end */

static char *path_of(const char *given, const char *env, const char *otherwise)
{
    return strdup(given ? given : env_str(env, otherwise));
}

/* NULL has to stay NULL: a path that couldn't be made is found by looking through them all */
static char *path_in(const char *folder, const char *name)
{
    return folder ? lang_fmt_dup("%s/%s", folder, name) : NULL;
}

static int set_paths(Home *h, const HomeOpts *o)
{
    Paths *p = &h->at;
    char *service = path_of(o->service_dir, "HOMEPLUS_SERVICE_DIR", exe_dir());
    char *services = service ? parent_dir(service) : NULL, *usr = services ? parent_dir(services) : NULL;
    char *app = path_in(usr, "applications/" HOME_NATIVE_ID);
    p->app = app ? path_of(o->app_dir, "HOMEPLUS_APP_DIR", app) : NULL;
    p->initd = path_of(o->initd_dir, "HOMEPLUS_INITD_DIR", "/var/lib/webosbrew/init.d");
    char *webosbrew = p->initd ? parent_dir(p->initd) : NULL;
    p->boot_script = path_in(p->initd, "50-homeplus");
    p->boot_log = path_in(webosbrew, "homeplus-boot.log");
    p->boot_log_before = path_in(webosbrew, "homeplus-boot.log.1");
    p->boots_log = path_in(webosbrew, "homeplus-boots.log");
    p->binds = path_of(o->inputhook_binds, "HOMEPLUS_INPUTHOOK_BINDS", "/home/root/.config/lginputhook/keybinds.json");
    p->hook = p->binds ? parent_dir(p->binds) : NULL;
    char *hook_service = path_in(services, HOOK_SERVICE);
    p->hook_service = hook_service ? path_of(o->inputhook_service, "HOMEPLUS_INPUTHOOK_SERVICE", hook_service) : NULL;
    p->hook_mark = path_of(o->inputhook_mark, "HOMEPLUS_INPUTHOOK_MARK", "/tmp/inputhook");
    p->hook_tried = path_of(o->inputhook_tries, "HOMEPLUS_INPUTHOOK_TRIES", "/tmp/homeplus-inputhook-tries");
    p->home_script = path_in(p->hook, "homeplus-home.sh");
    p->settings_script = path_in(p->hook, "homeplus-settings.sh");
    p->input_script = path_in(p->hook, "homeplus-input.sh");
    p->settings_key = path_in(service, "settings-key.sh"); /* (Home+ 0.11's bind ran it: up to 0.33 it was there) */
    p->key_program = path_in(service, "homeplus-key");
    p->elevation = path_of(o->elevation_dir, "HOMEPLUS_ELEVATION_DIR", "/var/luna-service2-dev");
    p->mounts = path_of(o->mounts_file, "HOMEPLUS_MOUNTS_FILE", "/proc/mounts");
    p->mountinfo = path_of(o->mountinfo_file, "HOMEPLUS_MOUNTINFO_FILE", "/proc/self/mountinfo");
    p->mount_bin = path_of(o->mount_bin, "HOMEPLUS_MOUNT_BIN", "mount");
    p->umount_bin = path_of(o->umount_bin, "HOMEPLUS_UMOUNT_BIN", "umount");
    p->ls_control_bin = path_of(o->ls_control_bin, "HOMEPLUS_LS_CONTROL_BIN", "ls-control");
    free(service);
    free(services);
    free(usr);
    free(app);
    free(webosbrew);
    free(hook_service);
    for (size_t i = 0; i < sizeof *p / sizeof(char *); i++) {
        if (!((char **)p)[i]) return 0;
    }
    return 1;
}

static int ms_of(int given, const char *env, int otherwise)
{
    int ms = given > 0 ? given : env_int(env, otherwise);
    return ms > 0 ? ms : otherwise;
}

static int uninstall_delay(int given)
{
    if (given) return given > 0 ? given : 0;
    const char *set = env_str_raw("HOMEPLUS_UNINSTALL_DELAY_MS", NULL);
    char *end = NULL;
    long ms = set ? strtol(set, &end, 10) : 800;
    return set && *end ? 800 : ms > 0 ? (int)ms : 0;
}

/* The parts of its own that Home has */
static int make_parts(Home *h, const HomeOpts *o)
{
    char *script = path_in(h->at.app, "init.d/50-homeplus"), *apps = parent_dir(h->at.app);
    int port = ms_of(o->port, "HOMEPLUS_PORT", 47823);
    char *api = lang_fmt_dup("http://127.0.0.1:%d/api/key", port);
    if (script && apps && api) {
        h->boot_history = boot_history_new(&(BootHistoryOpts){
            .loop = h->loop, .file = h->at.boots_log, .script_file = script, .script_mark = o->boot_script_mark,
            .boot_id_file = o->boot_id_file, .uptime_file = o->uptime_file,
        });
        h->reload_guard = reload_guard_new(&(ReloadGuardOpts){ .loop = h->loop, .missing_fn = on_system_ui_known, .ctx = h });
        h->keyfilter = keyfilter_new(&(KeyFilterOpts){
            .loop = h->loop, .api = api, .app_id = HOME_NATIVE_ID, .lg_home_fn = lg_home_for, .dir_fn = cfg_dir_for, .token_fn = key_token_for,
            .rebuilt_fn = on_filters_rebuilt, .ctx = h,
        });
        h->chooser = home_chooser_new(&(HomeChooserOpts){
            .loop = h->loop, .apps_dir = apps, .release_file = o->release_file, .state_dir = o->home_chooser_dir,
            .check_ms = o->home_chooser_check_ms, .on_change = on_chooser_change, .ctx = h,
        });
        h->default_home = default_home_new(&(DefaultHomeOpts){
            .loop = h->loop, .app_dir = h->at.app, .init_dir = h->at.initd, .state_dir = o->default_home_dir, .runtime_dir = o->runtime_dir,
            .power_fn = power_now, .suspend_fn = suspend, .resume_fn = resume, .read_config_fn = read_cfg_for, .write_config_fn = write_cfg_for,
            .config_path_fn = cfg_file_for, .is_root_fn = as_root_for, .ctx = h,
        });
    }
    free(script);
    free(apps);
    free(api);
    return h->boot_history && h->reload_guard && h->keyfilter && h->chooser && h->default_home;
}

Home *home_new(const HomeOpts *o)
{
    Home *h = o && o->loop ? calloc(1, sizeof *h) : NULL;
    if (!h) return NULL;
    h->loop = o->loop;
    h->work = o->work;
    h->version = strdup(o->version ? o->version : HOMEPLUS_VERSION);
    h->binds_retry_ms = ms_of(o->binds_retry_ms, "HOMEPLUS_BINDS_RETRY_MS", 60000);
    h->trial_ms = ms_of(o->trial_ms, "HOMEPLUS_HOME_TRIAL_MS", 60000);
    h->uninstall_delay_ms = uninstall_delay(o->uninstall_delay_ms);
    h->uninstall_wait_ms = ms_of(o->uninstall_wait_ms, "HOMEPLUS_UNINSTALL_WAIT_MS", 15000);
    h->uninstall_poll_ms = ms_of(o->uninstall_poll_ms, "HOMEPLUS_UNINSTALL_POLL_MS", 250);
    h->start_ms = o->start_ms > 0 ? o->start_ms : 120000;
    h->coming_ms = o->coming_ms > 0 ? o->coming_ms : 10000;
    h->skip_startup_timers = o->skip_startup_timers;
    h->on_emit = o->on_emit;
    h->on_foreground_changed = o->on_foreground_changed;
    h->on_app_life = o->on_app_life;
    h->on_stop_overlay = o->on_stop_overlay;
    h->probe_piccap = o->probe_piccap;
    h->is_root_fn = o->is_root_fn;
    h->read_config_fn = o->read_config_fn;
    h->write_config_fn = o->write_config_fn;
    h->config_dir_fn = o->config_dir_fn;
    h->config_path_fn = o->config_path_fn;
    h->ctx = o->ctx;
    h->tv_on = 1;
    h->takeover_landed = 1;
    h->binds_fd = -1;
#ifdef __APPLE__
    h->binds_dir_fd = h->binds_file_fd = -1;
#endif
    h->life = (Watch){ .h = h, .name = "app life", .uri = APPMGR "/getAppLifeEvents", .on_msg = on_life, .on_start = o->on_life_subscribed };
    h->power = (Watch){ .h = h, .name = "power", .uri = "luna://com.webos.service.tvpower/power/getPowerState", .quiet = 1, .on_msg = on_power };
    h->foreground = (Watch){ .h = h, .name = "foreground", .uri = APPMGR "/getForegroundAppInfo", .on_msg = on_front };
    if (!h->version || !set_paths(h, o) || !make_parts(h, o)) {
        home_free(h);
        return NULL;
    }
    return h;
}

static void on_recovered(int ok, const LangProblem *err, void *ctx)
{
    if (!ok) log_msg("default Home recovery: %s", problem_message(err));
}

static void recover(void *arg)
{
    default_home_recover(((Home *)arg)->default_home, on_recovered, NULL);
}

static void on_started_mode(int ok, LangProblem *err, void *ctx)
{
    if (!ok) log_msg("home mode error %s", problem_message(err));
    problem_free(err);
}

static void on_home_mode_timer(Loop *loop, void *arg)
{
    Home *h = arg;
    h->home_mode_timer = 0;
    home_apply_mode(h, on_started_mode, NULL);
}

static void on_boot_script_timer(Loop *loop, void *arg)
{
    Home *h = arg;
    h->boot_script_timer = 0;
    home_install_boot_script(h);
}

void home_start(Home *h)
{
    if (!h) return;
    if (as_root(h)) {
        boot_history_start(h->boot_history, h->version);
        if (home_lg_panels_are_apps(h)) log_msg("webOS 26: no key filter, and the Control Center over other apps is a page in an app's window");
        reload_guard_start(h->reload_guard); /* (watching before the key filter's first change) */
        keyfilter_start(h->keyfilter);
        home_chooser_start(h->chooser); /* (once the key filter is: Home Chooser there takes Home+'s out of its list) */
        read_hook_tries(h);
        watch_binds(h->loop, h);
    }
    if (!h->skip_startup_timers) {
        later(h, 0, recover, h);
        h->home_mode_timer = loop_timer_add(h->loop, 1500, 0, on_home_mode_timer, h);
        h->boot_script_timer = loop_timer_add(h->loop, 2000, 0, on_boot_script_timer, h);
    }
    watch(&h->life);
    watch(&h->power);
    watch(&h->foreground);
}

void home_free(Home *h)
{
    if (!h) return;
    luna_cancel(h->life.id);
    luna_cancel(h->power.id);
    luna_cancel(h->foreground.id);
    clear_trial(h);
    home_clear_wake(h);
    stop_background(h);
    h->closing = 1; /* what's asked from here on fails at once: whatever is under way runs to its end */
    while (h->laters) {
        Later *l = h->laters;
        h->laters = l->next;
        loop_timer_cancel(h->loop, l->id);
        free(l);
    }
    while (h->calls) {
        luna_cancel(h->calls->id);
        call_over(NULL, h->calls);
    }
    while (h->jobs) job_over(h->jobs, ENDING);

    /* Each part calls whoever waits for it, who may ask another: one that's gone is NULL, and says no */
    KeyFilter *filter = h->keyfilter;
    HomeChooser *chooser = h->chooser;
    DefaultHome *system = h->default_home;
    ReloadGuard *guard = h->reload_guard;
    h->keyfilter = NULL;
    keyfilter_free(filter);
    h->chooser = NULL;
    home_chooser_free(chooser);
    h->default_home = NULL;
    default_home_free(system);
    h->reload_guard = NULL;
    reload_guard_free(guard);
    boot_history_free(h->boot_history);

    for (size_t i = 0; i < sizeof h->at / sizeof(char *); i++) free(((char **)&h->at)[i]);
    while (h->coming) unstamp(&h->coming, h->coming->app);
    while (h->quit) unstamp(&h->quit, h->quit->app);
    free(h->version);
    free(h->last_foreground);
    free(h->emptied_app);
    free(h->power_state);
    free(h->wake_input);
    free(h->wake_timer_app);
    free(h->lg_page);
    free(h->redirect_target);
    free(h->binds_bad);
    free(h);
}

/* Home+ native service: Homebrew Channel release checks & update notices
 * (service/update-release.js and service/updates.js). */
#include "updates.h"

#include <ctype.h>
#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "http_client.h"
#include "service.h"
#include "util.h"

#define UPDATES_DAY_MS          (24LL * 60 * 60 * 1000)
#define UPDATES_RETRY_MS        (60LL * 60 * 1000)
#define UPDATES_DEFAULT_START   30000LL
#define UPDATES_FETCH_TIMEOUT   30000
#define UPDATES_MAX_BODY        (1024 * 1024)

/* ------------------------------------------------------------------ release helpers */

int updates_parse_version(const char *value, int out[3])
{
    if (!value || !value[0]) return -1;
    const char *p = value;
    for (int part = 0; part < 3; part++) {
        if (!isdigit((unsigned char)*p)) return -1;
        if (*p == '0' && isdigit((unsigned char)p[1])) return -1; /* no leading zeros */
        long n = 0;
        while (isdigit((unsigned char)*p)) {
            n = n * 10 + (*p - '0');
            if (n > 999999) return -1;
            p++;
        }
        if (out) out[part] = (int)n;
        if (part < 2) {
            if (*p != '.') return -1;
            p++;
        }
    }
    return *p == '\0' ? 0 : -1;
}

int updates_compare_versions(const char *a, const char *b, int *out_cmp)
{
    int x[3], y[3];
    if (updates_parse_version(a, x) != 0 || updates_parse_version(b, y) != 0) return -1;
    int cmp = 0;
    for (int i = 0; i < 3; i++) {
        if (x[i] != y[i]) { cmp = x[i] < y[i] ? -1 : 1; break; }
    }
    if (out_cmp) *out_cmp = cmp;
    return 0;
}

void updates_plain(const char *src, char *out, size_t cap, size_t limit)
{
    if (!out || cap == 0) return;
    if (limit == 0) limit = 4000;
    size_t w = 0, units = 0;
    /* the limit is JavaScript's, in UTF-16 units; a character is taken whole */
    const unsigned char *p = (const unsigned char *)(src ? src : "");
    while (*p) {
        unsigned char c = *p;
        if ((c <= 0x08) || (c >= 0x0b && c <= 0x1f) || c == 0x7f) {
            p++;
            continue;
        }
        size_t len = 1;
        while ((p[len] & 0xC0) == 0x80) len++;
        units += c >= 0xF0 ? 2 : 1;
        if (units > limit || w + len >= cap) break;
        memcpy(out + w, p, len);
        w += len;
        p += len;
    }
    out[w] = '\0';
}

int updates_fetch_release_sync(const char *url_override, WorkTask *task,
                               char *out_id, size_t id_cap,
                               char *out_ver, size_t ver_cap,
                               LangProblem **out_err)
{
    if (out_err) *out_err = NULL;
    if (out_id && id_cap) out_id[0] = '\0';
    if (out_ver && ver_cap) out_ver[0] = '\0';

    const char *url = url_override ? url_override : env_str("HOMEPLUS_UPDATES_URL", UPDATES_DEFAULT_URL);
    const HttpClientHeader hdrs[2] = {
        { "Accept", "application/json" },
        { "User-Agent", "HomePlus-Updater" }
    };
    HttpClientReq req;
    memset(&req, 0, sizeof req);
    req.method = "GET";
    req.url = url;
    req.headers = hdrs;
    req.nheaders = 2;
    req.timeout_ms = UPDATES_FETCH_TIMEOUT;
    req.deadline_ms = UPDATES_FETCH_TIMEOUT;
    req.max_body_bytes = UPDATES_MAX_BODY;

    HttpClientResp resp;
    memset(&resp, 0, sizeof resp);
    if (http_fetch(&req, task, &resp) != 0) {
        if (out_err) {
            if (resp.err == HTTP_ERR_TIMEOUT) *out_err = problem_raw(tn("Update request timed out"));
            else if (resp.err == HTTP_ERR_TOO_LARGE) *out_err = problem_raw(tn("Release response exceeds size limit"));
            else if (resp.err == HTTP_ERR_TRUNCATED) *out_err = problem_raw(tn("Incomplete release response"));
            else *out_err = problem_raw(resp.error[0] ? resp.error : "Update request failed");
        }
        http_client_resp_free(&resp);
        return -1;
    }

    if (resp.status != 200) {
        if (out_err) *out_err = problem("Release check returned HTTP %d", resp.status);
        http_client_resp_free(&resp);
        return -1;
    }

    /* as JSON.parse: nothing after the value */
    cJSON *entry = resp.body ? cJSON_ParseWithLengthOpts(resp.body, resp.body_len + 1, NULL, 1) : NULL;
    http_client_resp_free(&resp);
    if (!cJSON_IsObject(entry)) {
        cJSON_Delete(entry);
        if (out_err) *out_err = problem_raw(tn("No Home+ release in the Homebrew Channel"));
        return -1;
    }

    const cJSON *eid = cJSON_GetObjectItemCaseSensitive(entry, "id");
    const cJSON *manifest = cJSON_GetObjectItemCaseSensitive(entry, "manifest");
    const cJSON *mid = cJSON_IsObject(manifest) ? cJSON_GetObjectItemCaseSensitive(manifest, "id") : NULL;
    const cJSON *mver = cJSON_IsObject(manifest) ? cJSON_GetObjectItemCaseSensitive(manifest, "version") : NULL;

    if (!cJSON_IsString(eid) || strcmp(eid->valuestring, NATIVE_ID) != 0 ||
        !cJSON_IsString(mid) || strcmp(mid->valuestring, NATIVE_ID) != 0) {
        cJSON_Delete(entry);
        if (out_err) *out_err = problem_raw(tn("No Home+ release in the Homebrew Channel"));
        return -1;
    }
    if (!cJSON_IsString(mver) || updates_parse_version(mver->valuestring, NULL) != 0) {
        cJSON_Delete(entry);
        if (out_err) *out_err = problem_raw(tn("Invalid stable version"));
        return -1;
    }

    if (out_id && id_cap) snprintf(out_id, id_cap, "%s", NATIVE_ID);
    if (out_ver && ver_cap) snprintf(out_ver, ver_cap, "%s", mver->valuestring);
    cJSON_Delete(entry);
    return 0;
}

/* ------------------------------------------------------------------ controller */

typedef struct FetchToken {
    Updates *u; /* NULL if Updates was freed while in flight */
    struct FetchToken *next;
} FetchToken;

struct Updates {
    UpdatesOpts opts;
    char current_version[64];
    char upstream_version[64];
    char phase[16]; /* "idle", "checking", "ready", "error" */
    const char *title_en;
    int has_summary;
    const char *message_en;
    LangProblem *failed; /* kept for dynamic re-translation in updates_state_json() */
    int has_candidate;
    char candidate_version[64];
    int checking;
    int closed;
    LoopTimerId timer;
    WorkId work_id;
    FetchToken *tokens;
};

static cJSON *do_read_config(Updates *u)
{
    if (u->opts.read_config) {
        cJSON *c = u->opts.read_config(u->opts.ctx);
        return cJSON_IsObject(c) ? c : (cJSON_Delete(c), cJSON_CreateObject());
    }
    return config_read();
}

static int do_write_config(Updates *u, const cJSON *cfg)
{
    if (u->opts.write_config) return u->opts.write_config(cfg, u->opts.ctx);
    return config_write(cfg);
}

static int64_t do_now_ms(Updates *u)
{
    if (u->opts.now_ms) return u->opts.now_ms(u->opts.ctx);
    return clock_now_ms();
}

static const cJSON *prefs_obj(const cJSON *cfg)
{
    const cJSON *u = cJSON_IsObject(cfg) ? cJSON_GetObjectItemCaseSensitive(cfg, "updates") : NULL;
    return cJSON_IsObject(u) ? u : NULL;
}

static int prefs_automatic(const cJSON *cfg)
{
    const cJSON *p = prefs_obj(cfg);
    const cJSON *a = p ? cJSON_GetObjectItemCaseSensitive(p, "automatic") : NULL;
    return cJSON_IsTrue(a) ? 1 : 0;
}

static void prefs_ignored(const cJSON *cfg, char out[64])
{
    out[0] = '\0';
    const cJSON *p = prefs_obj(cfg);
    const cJSON *v = p ? cJSON_GetObjectItemCaseSensitive(p, "ignoredVersion") : NULL;
    if (cJSON_IsString(v) && updates_parse_version(v->valuestring, NULL) == 0) {
        snprintf(out, 64, "%s", v->valuestring);
    }
}

static int64_t prefs_next_check(const cJSON *cfg)
{
    const cJSON *p = prefs_obj(cfg);
    const cJSON *n = p ? cJSON_GetObjectItemCaseSensitive(p, "nextCheck") : NULL;
    return cJSON_IsNumber(n) ? (int64_t)n->valuedouble : 0;
}

/* -1 when it couldn't be written (errno says why, if anything does) */
static int merge_save_updates(Updates *u, const cJSON *patch)
{
    cJSON *cfg = do_read_config(u);
    if (!cfg) return -1;
    cJSON *cur = cJSON_GetObjectItemCaseSensitive(cfg, "updates");
    if (!cJSON_IsObject(cur)) {
        cJSON_DeleteItemFromObjectCaseSensitive(cfg, "updates");
        cur = cJSON_AddObjectToObject(cfg, "updates");
    }
    int rc = -1;
    if (cur) {
        for (const cJSON *item = patch->child; item; item = item->next) {
            cJSON *value = cJSON_Duplicate(item, 1);
            if (cJSON_GetObjectItemCaseSensitive(cur, item->string))
                cJSON_ReplaceItemInObjectCaseSensitive(cur, item->string, value);
            else
                cJSON_AddItemToObject(cur, item->string, value);
        }
        errno = 0;
        rc = do_write_config(u, cfg);
    }
    cJSON_Delete(cfg);
    return rc < 0 ? -1 : 0;
}

static LangProblem *write_problem(void)
{
    return problem_raw(errno ? strerror(errno) : "write failed");
}

static void show_candidate(Updates *u, const char *ver)
{
    u->has_candidate = 1;
    snprintf(u->candidate_version, sizeof u->candidate_version, "%s", ver);
    snprintf(u->upstream_version, sizeof u->upstream_version, "%s", ver);
    snprintf(u->phase, sizeof u->phase, "ready");
    u->title_en = tn("Home+ Update Available");
    u->has_summary = 1;
    u->message_en = tn("To update, choose Home+ there and press Update.");
}

static int normalise_release(const char *id, const char *ver, LangProblem **out_err)
{
    if (!id || strcmp(id, NATIVE_ID) != 0) {
        if (out_err) *out_err = problem_raw(tn("Invalid Homebrew Channel release"));
        return -1;
    }
    if (!ver || updates_parse_version(ver, NULL) != 0) {
        if (out_err) *out_err = problem_raw(tn("Invalid stable version"));
        return -1;
    }
    return 0;
}

/* ------------------------------------------------------------------ async check */

static void on_fetch_complete(int ok, const char *id, const char *version,
                              LangProblem *err, void *done_ctx)
{
    FetchToken *tok = done_ctx;
    Updates *u = tok->u;
    if (u) {
        FetchToken **pp = &u->tokens;
        while (*pp) {
            if (*pp == tok) { *pp = tok->next; break; }
            pp = &(*pp)->next;
        }
    }
    free(tok);

    if (!u) {
        problem_free(err);
        return;
    }
    u->work_id = 0;

    LangProblem *norm_err = NULL;
    if (ok && normalise_release(id, version, &norm_err) != 0) {
        ok = 0;
        problem_free(err);
        err = norm_err;
    }

    int cmp = 0;
    if (ok && updates_compare_versions(version, u->current_version, &cmp) != 0) {
        ok = 0;
        problem_free(err);
        err = problem_raw(tn("Invalid stable version"));
    }

    if (ok) {
        problem_free(err);
        err = NULL;
        problem_free(u->failed);
        u->failed = NULL;

        if (cmp <= 0) {
            u->has_candidate = 0;
            u->candidate_version[0] = '\0';
            snprintf(u->upstream_version, sizeof u->upstream_version, "%s", version);
            snprintf(u->phase, sizeof u->phase, "idle");
            u->title_en = tn("Home+ Updates");
            u->has_summary = 0;
            u->message_en = tn("Home+ is up to date");
        } else {
            show_candidate(u, version);
        }

        int64_t at = do_now_ms(u); /* read once so nextCheck - lastCheck == DAY_MS exactly */
        cJSON *patch = cJSON_CreateObject();
        if (patch) {
            cJSON_AddNumberToObject(patch, "lastCheck", (double)at);
            cJSON_AddNumberToObject(patch, "nextCheck", (double)(at + UPDATES_DAY_MS));
            cJSON *cached = cJSON_AddObjectToObject(patch, "cached");
            if (cached) {
                cJSON_AddStringToObject(cached, "id", NATIVE_ID);
                cJSON_AddStringToObject(cached, "version", version);
            }
            if (merge_save_updates(u, patch) != 0) {
                ok = 0; /* (a check that can't be kept has failed) */
                err = write_problem();
            }
            cJSON_Delete(patch);
        }
    }
    if (!ok) {
        u->has_candidate = 0;
        u->candidate_version[0] = '\0';
        problem_free(u->failed);
        u->failed = err ? err : problem_raw("Update check failed");
        snprintf(u->phase, sizeof u->phase, "error");
        u->title_en = tn("Home+ Update Status");
        u->has_summary = 0;
        u->message_en = "";

        /* Keep error state without wedging `checking` even if write_config fails */
        cJSON *patch = cJSON_CreateObject();
        if (patch) {
            cJSON_AddNumberToObject(patch, "nextCheck", (double)(do_now_ms(u) + UPDATES_RETRY_MS));
            merge_save_updates(u, patch);
            cJSON_Delete(patch);
        }
    }
    u->checking = 0;
}

typedef struct {
    FetchToken *tok;
    int ok;
    char id[128];
    char version[64];
    LangProblem *err;
} DefaultFetchJob;

static void default_fetch_worker(WorkTask *task, void *ctx)
{
    DefaultFetchJob *j = ctx;
    j->ok = updates_fetch_release_sync(NULL, task, j->id, sizeof j->id,
                                       j->version, sizeof j->version, &j->err) == 0;
}

static void default_fetch_done(Loop *loop, void *ctx, int cancelled)
{
    (void)loop;
    DefaultFetchJob *j = ctx;
    if (cancelled) {
        problem_free(j->err);
        if (j->tok) {
            Updates *u = j->tok->u;
            if (u) {
                FetchToken **pp = &u->tokens;
                while (*pp) {
                    if (*pp == j->tok) { *pp = j->tok->next; break; }
                    pp = &(*pp)->next;
                }
                u->work_id = 0;
                u->checking = 0;
            }
            free(j->tok);
        }
        free(j);
        return;
    }
    on_fetch_complete(j->ok, j->id, j->version, j->err, j->tok);
    free(j);
}

static void start_check(Updates *u)
{
    if (u->checking || u->closed) return;
    u->checking = 1;
    problem_free(u->failed);
    u->failed = NULL;
    snprintf(u->phase, sizeof u->phase, "checking");
    u->message_en = tn("Checking releases");

    FetchToken *tok = calloc(1, sizeof *tok);
    if (!tok) {
        u->checking = 0;
        return;
    }
    tok->u = u;
    tok->next = u->tokens;
    u->tokens = tok;

    if (u->opts.fetch_release) {
        u->opts.fetch_release(on_fetch_complete, tok, u->opts.ctx);
        return;
    }
    if (!u->opts.work) {
        on_fetch_complete(0, NULL, NULL, problem_raw("Update worker unavailable"), tok);
        return;
    }

    DefaultFetchJob *job = calloc(1, sizeof *job);
    if (!job) {
        on_fetch_complete(0, NULL, NULL, problem_raw("out of memory"), tok);
        return;
    }
    job->tok = tok;
    u->work_id = work_submit(u->opts.work, default_fetch_worker, default_fetch_done, job);
    if (u->work_id == 0) {
        free(job);
        on_fetch_complete(0, NULL, NULL, problem_raw("Update worker unavailable"), tok);
    }
}

static void on_schedule_tick(Loop *loop, void *ctx)
{
    (void)loop;
    Updates *u = ctx;
    u->timer = 0;
    if (u->closed) return;

    cJSON *cfg = do_read_config(u);
    int run = cfg && prefs_automatic(cfg) && do_now_ms(u) >= prefs_next_check(cfg);
    cJSON_Delete(cfg);
    if (run) start_check(u);

    if (!u->closed) {
        u->timer = loop_timer_add(u->opts.loop, UPDATES_RETRY_MS, 0, on_schedule_tick, u);
    }
}

/* ------------------------------------------------------------------ public API */

Updates *updates_new(const UpdatesOpts *opts)
{
    if (!opts || !opts->loop) return NULL;
    Updates *u = calloc(1, sizeof *u);
    if (!u) return NULL;
    u->opts = *opts;
    snprintf(u->current_version, sizeof u->current_version, "%s",
             opts->version ? opts->version : HOMEPLUS_VERSION);
    snprintf(u->phase, sizeof u->phase, "idle");
    u->title_en = tn("Home+ Updates");
    u->has_summary = 0;
    u->message_en = "";

    /* Load cached Homebrew Channel release if valid and newer; ignore legacy GitHub caches */
    cJSON *cfg = do_read_config(u);
    const cJSON *p = prefs_obj(cfg);
    const cJSON *cached = p ? cJSON_GetObjectItemCaseSensitive(p, "cached") : NULL;
    if (cJSON_IsObject(cached)) {
        const cJSON *cid = cJSON_GetObjectItemCaseSensitive(cached, "id");
        const cJSON *cver = cJSON_GetObjectItemCaseSensitive(cached, "version");
        int cmp = 0;
        if (cJSON_IsString(cid) && cJSON_IsString(cver) &&
            normalise_release(cid->valuestring, cver->valuestring, NULL) == 0 &&
            updates_compare_versions(cver->valuestring, u->current_version, &cmp) == 0 && cmp > 0) {
            show_candidate(u, cver->valuestring);
        }
    }
    cJSON_Delete(cfg);
    return u;
}

void updates_start(Updates *u)
{
    if (!u || u->timer || u->closed) return;
    int64_t delay = u->opts.startup_delay_ms >= 0
        ? u->opts.startup_delay_ms
        : env_i64("HOMEPLUS_UPDATES_STARTUP_MS", UPDATES_DEFAULT_START);
    if (delay < 0) delay = UPDATES_DEFAULT_START;
    u->timer = loop_timer_add(u->opts.loop, delay, 0, on_schedule_tick, u);
}

void updates_close(Updates *u)
{
    if (!u) return;
    u->closed = 1;
    if (u->timer) {
        loop_timer_cancel(u->opts.loop, u->timer);
        u->timer = 0;
    }
    if (u->work_id && u->opts.work) {
        work_cancel(u->opts.work, u->work_id);
        u->work_id = 0;
    }
}

void updates_free(Updates *u)
{
    if (!u) return;
    updates_close(u);
    FetchToken *cur = u->tokens;
    u->tokens = NULL;
    while (cur) {
        FetchToken *next = cur->next;
        cur->u = NULL;
        cur->next = NULL;
        cur = next;
    }
    problem_free(u->failed);
    free(u);
}

cJSON *updates_state_json(Updates *u)
{
    if (!u) return NULL;
    cJSON *cfg = do_read_config(u);
    int automatic = prefs_automatic(cfg);
    char ignored_ver[64];
    prefs_ignored(cfg, ignored_ver);
    cJSON_Delete(cfg);

    int cmp = 0;
    int prompt = u->has_candidate && !u->checking && automatic &&
                 (!ignored_ver[0] ||
                  (updates_compare_versions(u->candidate_version, ignored_ver, &cmp) == 0 && cmp > 0));

    const char *title = tr(u->title_en);
    char *summary = u->has_summary
        ? lang_fmt_dup(tr("Home+ %s is in the Homebrew Channel."), u->upstream_version)
        : strdup("");

    char msg_plain[12004]; /* (4000 UTF-16 units) */
    if (u->failed) {
        char *shown = lang_shown(u->failed);
        updates_plain(shown ? shown : "", msg_plain, sizeof msg_plain, 4000);
        free(shown);
    } else {
        snprintf(msg_plain, sizeof msg_plain, "%s",
                 (u->message_en && u->message_en[0]) ? tr(u->message_en) : "");
    }

    cJSON *o = cJSON_CreateObject();
    if (o) {
        cJSON_AddBoolToObject(o, "returnValue", 1);
        cJSON_AddStringToObject(o, "currentVersion", u->current_version);
        cJSON_AddStringToObject(o, "upstreamVersion", u->upstream_version);
        cJSON_AddStringToObject(o, "phase", u->phase);
        cJSON_AddBoolToObject(o, "automatic", automatic);
        cJSON_AddBoolToObject(o, "prompt", prompt);
        cJSON_AddStringToObject(o, "ignoredVersion", ignored_ver);
        cJSON_AddStringToObject(o, "title", title ? title : "");
        cJSON_AddStringToObject(o, "summary", summary ? summary : "");
        cJSON_AddStringToObject(o, "message", msg_plain);
    }
    free(summary);
    return o;
}

static void maybe_log_preview_action(const cJSON *body)
{
    if (!env_str("HOMEPLUS_LUNA_MOCK", NULL)) return;
    const char *log_file = env_str("HOMEPLUS_PREVIEW_UPDATE_LOG", NULL);
    if (!log_file || !body) return;
    char *line = cJSON_PrintUnformatted(body);
    if (!line) return;
    FILE *f = fopen(log_file, "a");
    if (f) {
        fprintf(f, "%s\n", line);
        fclose(f);
    }
    free(line);
}

cJSON *updates_act(Updates *u, const cJSON *body, LangProblem **out_err)
{
    if (out_err) *out_err = NULL;
    if (!u) return NULL;
    maybe_log_preview_action(body);

    if (!cJSON_IsObject(body) && !cJSON_IsArray(body)) { /* (an array has no action: unknown) */
        if (out_err) *out_err = problem_raw("Invalid update action");
        return NULL;
    }
    const cJSON *act = cJSON_GetObjectItemCaseSensitive(body, "action");
    if (!cJSON_IsString(act)) {
        if (out_err) *out_err = problem_raw("Unknown update action");
        return NULL;
    }

    if (strcmp(act->valuestring, "automatic") == 0) {
        const cJSON *en = cJSON_GetObjectItemCaseSensitive(body, "enabled");
        if (!cJSON_IsBool(en)) {
            if (out_err) *out_err = problem_raw("Invalid automatic preference");
            return NULL;
        }
        int enabled = cJSON_IsTrue(en);
        cJSON *patch = cJSON_CreateObject();
        if (patch) {
            cJSON_AddBoolToObject(patch, "automatic", enabled);
            if (enabled) cJSON_AddNumberToObject(patch, "nextCheck", 0);
            int saved = merge_save_updates(u, patch);
            cJSON_Delete(patch);
            if (saved != 0) {
                if (out_err) *out_err = write_problem();
                return NULL;
            }
        }
        return updates_state_json(u);
    }

    if (strcmp(act->valuestring, "check") == 0) {
        start_check(u);
        return updates_state_json(u);
    }

    if (strcmp(act->valuestring, "keep") == 0) {
        const cJSON *ver = cJSON_GetObjectItemCaseSensitive(body, "version");
        if (!u->has_candidate || !cJSON_IsString(ver) ||
            strcmp(ver->valuestring, u->candidate_version) != 0) {
            if (out_err) *out_err = problem_raw(tn("The current release has changed"));
            return NULL;
        }
        cJSON *cfg = do_read_config(u);
        char cur_ignored[64];
        prefs_ignored(cfg, cur_ignored);
        cJSON_Delete(cfg);

        int cmp = 0;
        if (!cur_ignored[0] ||
            (updates_compare_versions(ver->valuestring, cur_ignored, &cmp) == 0 && cmp > 0)) {
            cJSON *patch = cJSON_CreateObject();
            if (patch) {
                cJSON_AddStringToObject(patch, "ignoredVersion", ver->valuestring);
                int saved = merge_save_updates(u, patch);
                cJSON_Delete(patch);
                if (saved != 0) {
                    if (out_err) *out_err = write_problem();
                    return NULL;
                }
            }
        }
        return updates_state_json(u);
    }

    if (out_err) *out_err = problem_raw("Unknown update action");
    return NULL;
}

/* Home+ native service: YouTube subscriptions Top Shelf + Google TV device OAuth. */
#ifndef HOMEPLUS_SVC_YOUTUBE_H
#define HOMEPLUS_SVC_YOUTUBE_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "lang.h"
#include "loop.h"
#include "work.h"

typedef struct YouTube YouTube;

typedef void (*YouTubeJsonCb)(cJSON *result, void *ctx);

typedef struct {
    Loop *loop;
    WorkPool *work;
    /* Optional config hooks; if NULL, defaults to config_read() / config_write() from util.h. */
    cJSON *(*read_config)(void *cb_ctx);
    int (*write_config)(const cJSON *cfg, void *cb_ctx);
    /* Optional event emitter (e.g. emits "featured"). */
    void (*emit)(const char *event, void *cb_ctx);
    /* Optional log hook (if NULL, uses log_msg() from util.h). */
    void (*log)(const char *line, void *cb_ctx);
    void *cb_ctx;
} YouTubeOpts;

/* Creates a YouTube client reading HOMEPLUS_GOOGLE_OAUTH and HOMEPLUS_YOUTUBE_API. */
YouTube *youtube_new(const YouTubeOpts *opts);

/* Cancels timers and in-flight requests and releases resources. */
void youtube_free(YouTube *yt);

/* Schedules the 30-second warm-up feed fetch if already signed in. */
void youtube_start(YouTube *yt);

/* Returns caller-owned {"configured":bool,"connected":bool,"pending":obj|null,"error":str}. */
cJSON *youtube_status(YouTube *yt);

/* Validates and saves Google OAuth Client ID and secret; forgets sign-in if Client ID changed.
 * Returns caller-owned status JSON on success, or NULL with caller-owned *out_err (problem_free). */
cJSON *youtube_setup(YouTube *yt, const char *client_id, const char *secret,
                     LangProblem **out_err);

/* Starts Google TV device OAuth sign-in flow and polling. Invokes cb with caller-owned status JSON. */
void youtube_start_device(YouTube *yt, YouTubeJsonCb cb, void *ctx);

/* Signs out locally, keeps OAuth client, emits "featured", and revokes token at Google in background.
 * Returns caller-owned status JSON, or NULL with caller-owned *err when config.json can't be written: then it's still
 * signed in. */
/* Another person is in use (their sign-in is in config.json by now): was and now are their ids. Each one's list stays here,
 * out of the way: Google counts what a new one costs. */
void youtube_switched(YouTube *yt, const char *was, const char *now);
void youtube_person_gone(YouTube *yt, const char *id);

cJSON *youtube_disconnect(YouTube *yt, LangProblem **err);

/* 1 while its list is still to come: signed in, and none is in yet in this run. */
int youtube_expected(YouTube *yt, const char *app_id);

/* Returns YouTube's Top Shelf {"kind":"subscriptions","provider":"","items":[...]} or NULL via cb. */
void youtube_featured(YouTube *yt, const char *app_id, YouTubeJsonCb cb, void *ctx);

/* Pure helpers. The char * ones are the caller's to free. */
int yt_duration(const char *iso);
char *yt_fit(const char *text, size_t max_bytes);
char *yt_blurb(const char *description);
char *yt_play_time(int seconds);
char *yt_age(int64_t ms);
/* Converts "yt:<11-char-id>" for app_id "youtube.leanback.v4" into "v=<11-char-id>".
 * Returns 1 on match (writes to out), 0 otherwise. */
int yt_content_id(const char *app_id, const char *id, char *out, size_t cap);

#endif /* HOMEPLUS_SVC_YOUTUBE_H */

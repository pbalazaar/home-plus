/* Home+ native service: Control Center overlay over other apps: QML, or on webOS 26 a page in a small app's window.
 * Handles systemUIManager launch lifecycle,
 * cache-busting qml-<mtime36> symlink, QML words, serialized 96x54 PNG
 * backdrop capture with Rec.601 dark-frame filtering & PicCap live pause,
 * event:"frame" long-poll waiters, 20s preload, 3s open-timeout fallback,
 * and deferred Home Chooser handoff. */
#ifndef HOMEPLUS_SVC_OVERLAY_H
#define HOMEPLUS_SVC_OVERLAY_H

#include <stdint.h>

#include "cJSON.h"
#include "control.h"
#include "loop.h"

typedef struct Overlay Overlay;

typedef void (*OverlayBoolCb)(int ok, const char *err, void *ctx);
typedef void (*OverlayDoneCb)(const char *err, void *ctx);
typedef void (*OverlayJsonCb)(cJSON *result, const char *err, void *ctx);
typedef void (*OverlayStrCb)(const char *str, void *ctx);

typedef struct {
    Loop *loop;
    Control *control; /* Control Center state provider (required for open) */

    const char *app_dir;   /* app folder containing qml/ControlCenter.qml */
    const char *native_id; /* NULL -> NATIVE_ID */
    const char *app_mgr;   /* NULL -> LUNA_APPMGR */
    int port;
    const char *token;

    /* Allowed settings app IDs (NULL-terminated or count-specified). */
    const char *const *settings_apps;
    int settings_apps_count;

    /* Allowed home targets for event:"open" (NULL -> default 7 targets). */
    const char *const *home_targets;
    int home_targets_count;

    /* Callbacks into host service / test doubles (ctx passed to each). */
    void *ctx;
    cJSON *(*read_config)(void *ctx);                      /* NULL -> config_read() */
    int (*wants_frames)(const cJSON *prefs, void *ctx);    /* NULL -> !(reduceTransparency || highContrast) */
    cJSON *(*state_for_prefs)(const cJSON *prefs, void *ctx); /* NULL -> default 4 prefs */

    /* Home Chooser integration (optional). */
    int (*hc_installed)(void *ctx);
    void (*hc_request)(const char *app_id, void *ctx, OverlayDoneCb cb, void *cb_ctx);

    /* PicCap Blur Over Video pause/resume (optional; wire ambient_pause/resume_capture). */
    void *pic_ctx;
    void (*pic_pause)(void *pic_ctx, ControlBoolCb cb, void *cb_ctx);
    void (*pic_resume)(void *pic_ctx);

    /* Key state / lifecycle / recents hooks. */
    int (*web_panel)(void *ctx);                           /* webOS 26: the panel is a page in an app's window */
    int (*preload_keys_on)(void *ctx);                     /* settingsKey.on || inputKey.on */
    void (*api_running)(void *ctx, OverlayJsonCb cb, void *cb_ctx);
    void (*image_file)(const char *kind, const char *id, void *ctx, OverlayStrCb cb, void *cb_ctx);
    void (*emit)(const char *event_name, void *ctx);
    void (*clear_wake)(void *ctx);
    int (*is_uninstalling)(void *ctx);
    const char *(*get_last_foreground)(void *ctx);
    void (*quick_settings)(void *ctx, OverlayDoneCb cb, void *cb_ctx);
    void (*input_picker)(void *ctx, OverlayDoneCb cb, void *cb_ctx);

    /* Optional test / tuning overrides (0 or NULL => env var or default). */
    int preload_delay_ms, preload_app_ms;
    int opened_timeout_ms;
    int home_chooser_close_ms;
    int home_chooser_exit_delay_ms;
    const char *frames_in;
    int capture_timeout_ms;
    double capture_rate;
    const char *capture_retry_ms;
    int skip_stale_cleanup;
} OverlayOpts;

Overlay *overlay_new(const OverlayOpts *opts);
void overlay_free(Overlay *ov);

int overlay_is_open(const Overlay *ov);

/* Writes current "file://<dir>/frame.png" or "" (when closed or no frames) into out. */
void overlay_frame_file(const Overlay *ov, char *out, size_t cap);

void overlay_set_frame_blur(Overlay *ov, int on);

/* Opens the overlay (list="" for full Control Center, "inputs" for Input key), at once, with the last state the
 * Control Center had: the TV is asked at the same time, and event:"opened" is answered with what it says.
 * Calls cb(1, NULL, ctx) if opened, cb(0, NULL, ctx) if superseded/cancelled,
 * or cb(0, err, ctx) on error. */
void overlay_open(Overlay *ov, const char *list, OverlayBoolCb cb, void *ctx);

/* Asks the already-open overlay to switch to or toggle Inputs without reloading state/frames. */
void overlay_again_input(Overlay *ov, OverlayDoneCb cb, void *ctx);

void overlay_close(Overlay *ov);
void overlay_stop(Overlay *ov);

/* Starts video frame capture on an already-open overlay that opened without frames. */
void overlay_start_frames(Overlay *ov);
void overlay_sync_frames(Overlay *ov, const cJSON *prefs);

/* Defers Home Chooser launch until event:"closed" arrives (with safety fallback timer).
 * Returns 0 on success, -1 if Home Chooser is not installed (writes localized key into err). */
int overlay_defer_home_chooser(Overlay *ov, char *err, size_t err_cap);

/* Has LG's compositor read the panel's files ahead, from 20 s on (HOMEPLUS_PRELOAD_MS; in the preview only with that), at the
 * first moment when nobody's at the remote. overlay_in_front(): the app that has come to the front. */
void overlay_start_preload(Overlay *ov);
void overlay_in_front(Overlay *ov, const char *app_id);
void overlay_page_asked(Overlay *ov); /* webOS 26: the panel's page is being read (the log says when) */

/* Handles POST /api/overlay payloads ("frame", "recents", "opened", "closed", "failed", "open"; the launcher's "rest").
 * For event:"frame" long-poll waits, returns a non-zero wait handle cancellable via
 * overlay_cancel_wait() (e.g. from http_req_hold close callback); otherwise returns 0.
 * event:"opened" is answered with {state} once the TV has been asked, when the panel opened with the state known from
 * before; one that opened with the TV's own answer, or has closed meanwhile, without.
 * Always invokes cb exactly once unless cancelled via overlay_cancel_wait(). */
uint64_t overlay_event(Overlay *ov, const cJSON *payload, OverlayJsonCb cb, void *ctx);
void overlay_cancel_wait(Overlay *ov, uint64_t wait_id);

#endif /* HOMEPLUS_SVC_OVERLAY_H */

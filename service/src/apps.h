/* Home+ native service: app indexing, recents, running, close/delete, system settings
 * apps, and local /icon/<id> + /art/<id> file serving. */
#ifndef HOMEPLUS_SVC_APPS_H
#define HOMEPLUS_SVC_APPS_H

#include "cJSON.h"
#include "http_server.h"
#include "inputs.h"
#include "lang.h"
#include "loop.h"

typedef struct Apps Apps;

typedef enum {
    APPS_IMG_ICON = 0,
    APPS_IMG_ART  = 1
} AppsImgKind;

/* Result callback returning a cJSON value (caller does NOT own result; duplicate if needed)
 * or non-NULL prob on failure (caller does NOT own prob). */
typedef void (*AppsJsonCb)(int err, const cJSON *result, const LangProblem *prob, void *ctx);
/* Resolved absolute filesystem path (or NULL if none found). */
typedef void (*AppsFileCb)(const char *file_path, void *ctx);

/* recents_file NULL -> HOMEPLUS_RECENTS_FILE or "/tmp/homeplus-recents.json". inputs may be NULL: no row of them. */
Apps *apps_new(Loop *loop, const char *recents_file, Inputs *inputs);
void apps_free(Apps *apps);

/* Indexes an already-fetched listApps array (also called internally by apps_list). */
void apps_index_json(Apps *apps, const cJSON *apps_arr);

/* Synchronous queries into the last indexed app table. */
const char *apps_title(const Apps *apps, const char *id);
const char *apps_folder(const Apps *apps, const char *id);
int apps_has_art(const Apps *apps, const char *id);
int apps_is_known(const Apps *apps, const char *id);
int apps_has(const Apps *apps, const char *id); /* the same; -1 before webOS has listed its apps */

/* Recents (lastUsed) tracking persisted safely via tmp_write/tmp_read. */
void apps_note_foreground(Apps *apps, const char *app_id);
void apps_forget_recent(Apps *apps, const char *app_id);

/* The visible home-screen apps, as a cJSON array: webOS is asked (listApps), but for one it gave a moment ago. */
void apps_list(Apps *apps, AppsJsonCb cb, void *ctx);
/* The last list there is, at once; it's asked for again behind if that was a while ago. */
void apps_list_known(Apps *apps, AppsJsonCb cb, void *ctx);
void apps_look(Apps *apps);  /* Home+ is coming to the front: they're asked for ahead of the launcher */
void apps_again(Apps *apps); /* they've changed, or their names have: webOS is asked anew next time */

/* The same, but while Settings' Inputs Row is on, Live TV and the inputs with something plugged in come first, for the
 * launcher's row above the apps ("input": true, "listed", "place", "active"). One that webOS lists as an app isn't in
 * the list twice. The apps wait for them 2 s at most (inputs.h). */
void apps_list_with_inputs(Apps *apps, AppsJsonCb cb, void *ctx);

/* Returns {"settings":[{"id":...,"label":...}, ...]} for installed LG settings apps. */
void apps_system_settings(Apps *apps, AppsJsonCb cb, void *ctx);

/* Returns {"apps":[...]} of running home-screen apps previously opened, newest first. */
void apps_running(Apps *apps, AppsJsonCb cb, void *ctx);

/* Closes one app (id) or all recent running apps (close_all != 0).
 * Returns {"returnValue":true,"closed":[...]}. */
void apps_close(Apps *apps, const char *id, int close_all, AppsJsonCb cb, void *ctx);

/* Deletes a removable non-system non-protected app via dev/remove or removeLaunchPoint.
 * Returns {"returnValue":true,"deleted":id}. */
void apps_remove(Apps *apps, const char *id, AppsJsonCb cb, void *ctx);

/* Resolves safe on-disk image path inside app's folderPath (fetching listApps if unknown). */
void apps_image_file(Apps *apps, AppsImgKind kind, const char *id, AppsFileCb cb, void *ctx);

/* Serves GET /icon/<encoded_id> and GET /art/<encoded_id> with realpath containment,
 * MIME allowlist, guessIcon fallback, and Cache-Control: max-age=604800. */
void apps_serve_icon(Apps *apps, HttpReq *req, const char *encoded_id);
void apps_serve_art(Apps *apps, HttpReq *req, const char *encoded_id);

/* "#rrggbb" in lower case for six hex digits, with or without "#"; "" for anything else. */
void apps_hex_color(const char *in, char out[8]);
/* Pure helper: MIME type for supported image file extensions, or NULL. */
const char *apps_mime_for_path(const char *path);

#endif /* HOMEPLUS_SVC_APPS_H */

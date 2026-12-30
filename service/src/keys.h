/* Home+ native service: the page on the local network that a phone opens from a QR code on the TV:
 * API keys, Emby's sign-in, or the wallpaper (a picture, or an Immich album's share link). Served on 0.0.0.0:<ephemeral> at /<128-bit hex> until what it
 * takes is saved, or its time runs out. */
#ifndef HOMEPLUS_SVC_KEYS_H
#define HOMEPLUS_SVC_KEYS_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"
#include "lang.h"
#include "loop.h"

typedef struct KeysPage KeysPage;

/* Returns 1 if the page that initiated an async Emby sign-in or an album is still open in the same mode. */
typedef int (*KeysStillOpenFn)(void *ctx);

/* Async completion callback for TMDB key validation, Emby sign-in or an album.
 * Transfers ownership of `err` (may be NULL when ok == 1) to KeysPage. */
typedef void (*KeysDoneCb)(int ok, LangProblem *err, void *done_ctx);

/* Async completion callback for Emby LAN server suggestion (value may be "" or NULL). */
typedef void (*KeysStrCb)(const char *value, void *done_ctx);

typedef struct {
    Loop *loop;
    int (*tmdb_configured)(void *ctx);
    int (*trakt_configured)(void *ctx);
    int (*youtube_configured)(void *ctx);
    const char *(*jellyfin_server_url)(void *ctx);
    int (*emby_connected)(void *ctx);

    void (*tmdb_set_key)(const char *key, KeysDoneCb done, void *done_ctx, void *ctx);
    int (*trakt_setup)(const char *client_id, const char *client_secret,
                       LangProblem **out_err, void *ctx);
    int (*youtube_setup)(const char *client_id, const char *client_secret,
                         LangProblem **out_err, void *ctx);
    int (*jellyfin_set_server)(const char *url, LangProblem **out_err, void *ctx);
    void (*emby_suggest)(KeysStrCb done, void *done_ctx, void *ctx);
    void (*emby_sign_in)(const char *url, const char *user, const char *password,
                         KeysStillOpenFn still_open, void *still_open_ctx,
                         KeysDoneCb done, void *done_ctx, void *ctx);
    /* The wallpaper's picture, as wallpaper_save(): NULL once kept, else why not (the page frees it). NULL here: the
     * page has no wallpaper mode. */
    LangProblem *(*wallpaper_save)(const void *data, size_t len, void *ctx);
    /* An Immich album's share link in its place, as immich_use(). NULL: the page asks for a picture only. */
    void (*wallpaper_album)(const char *link, KeysStillOpenFn still_open, void *still_open_ctx,
                            KeysDoneCb done, void *done_ctx, void *ctx);

    /* A name for someone of the household, and a picture, as the form's text (faces.h; "": none chosen): NULL once they're kept, else
     * why not (the page frees it). mine: the name of whoever is here already, "" where the page didn't ask. id: whose name it is,
     * "" for someone new. */
    LangProblem *(*person_save)(const char *id, const char *mine, const char *mine_picture, const char *name, const char *picture, int stay, void *ctx);
    /* What the page says of them: the name now, "" for someone new, and whether whoever is here needs a name too */
    void (*person_asked)(const char *id, char *name, size_t cap, int *wants_mine, void *ctx);

    void (*emit)(const char *event_name, void *ctx);
    void *ctx;
} KeysOpts;

KeysPage *keys_new(const KeysOpts *opts);
void keys_free(KeysPage *kp);

/* Opens the LAN keys page (or keeps it open, resetting its TTL).
 * `wanted`: "emby" for Emby sign-in, "wallpaper" for a picture or an album, NULL or anything else for the API keys.
 * Returns 0 on success, -1 on failure (setting *out_err if non-NULL; caller frees). */
int keys_open(KeysPage *kp, const char *wanted, LangProblem **out_err);
/* ...for the name and picture of someone of the household: id, or "" for someone new; stay: whoever is in use stays so, where someone new would be */
int keys_open_person(KeysPage *kp, const char *id, int stay, LangProblem **out_err);

/* Another person is in use: a page for an account's sign-in was for the one before, and closes. */
void keys_person_changed(KeysPage *kp);

/* Closes the LAN server immediately (destroying open sockets) and clears URL/secret. */
void keys_close(KeysPage *kp);

/* Returns newly allocated cJSON: { open, url, tmdb, trakt, youtube, jellyfin, emby }. */
cJSON *keys_status_json(const KeysPage *kp);

int keys_is_open(const KeysPage *kp);
int keys_wallpaper_open(const KeysPage *kp); /* ...for a wallpaper */
const char *keys_url(const KeysPage *kp);

/* Generates scale-10 QR PNG for the active URL. Returns 0 on ok (caller frees *out_png),
 * or -1 if the page is closed. */
int keys_qr_png(const KeysPage *kp, uint8_t **out_png, size_t *out_len);

#endif /* HOMEPLUS_SVC_KEYS_H */

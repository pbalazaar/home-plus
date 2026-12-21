/* Home+ native service: remote image proxy (/img/<16-hex>) with bounded LRU registry,
 * 64 MB disk cache, SSRF guard, redirect/size/deadline caps, and fallback (service/service.js). */
#ifndef HOMEPLUS_SVC_IMAGES_H
#define HOMEPLUS_SVC_IMAGES_H

#include <stddef.h>

#include "http_server.h"
#include "loop.h"
#include "work.h"

#define IMAGES_DEFAULT_MAX_ENTRIES 1024
#define IMAGES_DEFAULT_MAX_BYTES   (8 * 1024 * 1024)
#define IMAGES_DEFAULT_CACHE_MAX   (64 * 1024 * 1024)
#define IMAGES_DEFAULT_TIMEOUT_MS  15000
#define IMAGES_DEFAULT_DEADLINE_MS 30000
#define IMAGES_MAX_REDIRECTS       4

typedef struct Images Images;

typedef struct {
    const char *cache_dir;   /* NULL -> "<config_dir_path()>/images" */
    size_t max_entries;      /* 0 -> HOMEPLUS_REMOTE_IMAGES_MAX or 1024 */
    size_t max_image_bytes;  /* 0 -> 8 MiB */
    size_t cache_max_bytes;  /* 0 -> 64 MiB */
    int timeout_ms;          /* <= 0 -> HOMEPLUS_FETCH_TIMEOUT_MS or 15000 */
    int deadline_ms;         /* <= 0 -> HOMEPLUS_FETCH_DEADLINE_MS or 30000 */
    int trim_delay_ms;       /* <= 0 -> 10000 ms */
} ImagesOpts;

Images *images_new(Loop *loop, WorkPool *work, const ImagesOpts *opts);
void images_free(Images *im);

/* Registers url (with optional fallback_url) in the bounded LRU and writes "/img/<16-hex>"
 * into out_path (or "" if url is NULL/empty). Returns 1 if registered, 0 if url empty, -1 OOM. */
int images_register(Images *im, const char *url, const char *fallback_url,
                    char *out_path, size_t out_cap);
/* Convenience returning malloc'd "/img/<16-hex>" or "" (caller frees). */
char *images_register_dup(Images *im, const char *url, const char *fallback_url);

/* Serves GET /img/<16-hex> (key is the 16-hex portion after "/img/"; anything else is not found).
 * Uses disk cache on hit; else streams from upstream via WorkPool + http_client. */
void images_serve(Images *im, HttpReq *req, const char *key);

/* Computes the 16-hex SHA1 key used for /img/<key> and disk cache filenames. */
void images_key(const char *url, const char *fallback_url, char out[17]);

/* Forces an immediate disk cache trim (also triggered automatically after writes). */
void images_trim_now(Images *im);

#endif /* HOMEPLUS_SVC_IMAGES_H */

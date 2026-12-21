/* Home+ native service: fixed-allowlist About QR codes (service/about.js parity).
 * Only three fixed URLs exist: "project", "report", and "translation". Nothing caller-supplied
 * is ever encoded. */
#ifndef HOMEPLUS_SVC_ABOUT_H
#define HOMEPLUS_SVC_ABOUT_H

#include <stddef.h>
#include <stdint.h>

#define ABOUT_PROJECT_URL "https://github.com/pbalazaar/home-plus"

/* Generates a scale-10 QR PNG for `name` ("project", "report", or "translation").
 * `version` defaults to HOMEPLUS_VERSION if NULL; `lang_tag` defaults to "en" if NULL.
 * Returns 0 on success (caller frees *out_png), or -1 if `name` is not allowlisted or on error. */
int about_qr_png(const char *name, const char *version, const char *lang_tag,
                 uint8_t **out_png, size_t *out_len);

#endif /* HOMEPLUS_SVC_ABOUT_H */

/* Home+ native service: fixed-allowlist About QR codes (service/about.js parity). */
#include "about.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "qr.h"
#include "service.h"
#include "util.h"

int about_qr_png(const char *name, const char *version, const char *lang_tag,
                 uint8_t **out_png, size_t *out_len)
{
    if (out_png) *out_png = NULL;
    if (out_len) *out_len = 0;
    if (!name || !out_png || !out_len) return -1;

    const char *ver = version ? version : HOMEPLUS_VERSION;

    if (strcmp(name, "project") == 0) {
        return qr_png_str(ABOUT_PROJECT_URL, 10, out_png, out_len);
    }
    if (strcmp(name, "report") == 0) {
        char *enc_ver = url_encode(ver);
        if (!enc_ver) return -1;
        StrBuf url;
        sb_init(&url);
        int ok = sb_printf(&url, "%s/issues/new?template=compatibility.yml&version=%s",
                           ABOUT_PROJECT_URL, enc_ver) == 0;
        free(enc_ver);
        int rc = ok ? qr_png(url.data, url.len, 10, out_png, out_len) : -1;
        sb_free(&url);
        return rc;
    }
    if (strcmp(name, "translation") == 0) {
        const char *tag = lang_tag ? lang_tag : "en";
        char *enc_tag = url_encode(tag);
        char *enc_ver = url_encode(ver);
        if (!enc_tag || !enc_ver) {
            free(enc_tag);
            free(enc_ver);
            return -1;
        }
        StrBuf url;
        sb_init(&url);
        int ok = sb_printf(&url, "%s/issues/new?template=translation.yml&language=%s&version=%s",
                           ABOUT_PROJECT_URL, enc_tag, enc_ver) == 0;
        free(enc_tag);
        free(enc_ver);
        int rc = ok ? qr_png(url.data, url.len, 10, out_png, out_len) : -1;
        sb_free(&url);
        return rc;
    }
    return -1;
}

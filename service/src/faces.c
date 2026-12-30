/* Home+'s service: the people's own pictures. See faces.h. */
#include "faces.h"

#include <errno.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <unistd.h>

#include "util.h"
#include "wallpaper.h"

static int path_of(const char *id, char *out, size_t cap)
{
    const char *dir = config_dir_path();
    if (!dir || !*id || id[strspn(id, "0123456789")]) return -1; /* (an id is a number; a request's may be anything) */
    int n = snprintf(out, cap, "%s/face-%s.jpg", dir, id);
    return n < 0 || (size_t)n >= cap ? -1 : 0;
}

static void version_of(const uint8_t *jpeg, size_t len, char version[17])
{
    char hex[41];
    sha1_hex(jpeg, len, hex);
    snprintf(version, 17, "%.16s", hex);
}

LangProblem *face_read_form(const char *text, uint8_t **jpeg, size_t *len)
{
    *jpeg = NULL;
    *len = 0;
    if (!text || !*text) return NULL;
    size_t room = strlen(text) / 4 * 3 + 3;
    int w = 0, h = 0;
    if (room > FACE_BYTES + 3) return problem("The picture is too large");
    uint8_t *buf = malloc(room);
    if (!buf) return problem_raw(strerror(ENOMEM));
    if (base64_decode(text, buf, room, len) != 0 || !wallpaper_jpeg_size(buf, *len, &w, &h)) {
        free(buf);
        return problem("That isn’t a JPEG picture");
    }
    if (w > FACE_SIDE || h > FACE_SIDE) {
        free(buf);
        return problem("The picture is too large");
    }
    *jpeg = buf;
    return NULL;
}

int face_save(const char *id, const uint8_t *jpeg, size_t len, char version[17])
{
    char path[2048];
    if (path_of(id, path, sizeof path) < 0) return -1;
    if (write_file_atomic(path, jpeg, len, 0600) < 0) {
        log_msg("people: picture not saved: %s", strerror(errno));
        return -1;
    }
    version_of(jpeg, len, version);
    return 0;
}

uint8_t *face_load(const char *id, const char *version, size_t *len)
{
    char path[2048], is[17];
    *len = 0;
    if (path_of(id, path, sizeof path) < 0) return NULL;
    uint8_t *buf = (uint8_t *)read_file_all(path, FACE_BYTES, len);
    if (!buf) return NULL;
    version_of(buf, *len, is);
    if (!strcmp(is, version)) return buf;
    free(buf);
    return NULL;
}

void face_gone(const char *id)
{
    char path[2048];
    if (path_of(id, path, sizeof path) == 0) unlink(path);
}

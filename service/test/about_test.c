/* Unit tests for about.{c,h}: the three addresses the QR codes hold, their sizes, and that no other name gets one. */
#include "about.h"
#include "qr.h"
#include "service.h"
#include "util.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); failures++; } \
} while (0)

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

int main(void)
{
    /* 1. The codes match project, compatibility report, and translation form */
    {
        uint8_t *a = NULL, *b = NULL;
        size_t al = 0, bl = 0;
        CHECK(about_qr_png("project", "1.2.3", "de", &a, &al) == 0, "about project");
        CHECK(qr_png_str(ABOUT_PROJECT_URL, 10, &b, &bl) == 0, "qr project");
        CHECK(al == bl && memcmp(a, b, al) == 0, "project PNG equals qr_png(PROJECT)");
        free(a); free(b);

        CHECK(about_qr_png("report", "1.2.3", "de", &a, &al) == 0, "about report");
        CHECK(qr_png_str(ABOUT_PROJECT_URL "/issues/new?template=compatibility.yml&version=1.2.3", 10, &b, &bl) == 0, "qr report");
        CHECK(al == bl && memcmp(a, b, al) == 0, "report PNG matches");
        free(a); free(b);

        CHECK(about_qr_png("translation", "1.2.3", "de", &a, &al) == 0, "about translation");
        CHECK(qr_png_str(ABOUT_PROJECT_URL "/issues/new?template=translation.yml&language=de&version=1.2.3", 10, &b, &bl) == 0, "qr translation");
        CHECK(al == bl && memcmp(a, b, al) == 0, "translation PNG matches");
        free(a); free(b);

        CHECK(about_qr_png("translation", "1.2.3", NULL, &a, &al) == 0, "about translation default en");
        CHECK(qr_png_str(ABOUT_PROJECT_URL "/issues/new?template=translation.yml&language=en&version=1.2.3", 10, &b, &bl) == 0, "qr translation en");
        CHECK(al == bl && memcmp(a, b, al) == 0, "translation NULL lang defaults to en");
        free(a); free(b);

        /* Another address produces another picture */
        CHECK(qr_png_str(ABOUT_PROJECT_URL, 10, &a, &al) == 0, "qr1");
        CHECK(qr_png_str(ABOUT_PROJECT_URL "/", 10, &b, &bl) == 0, "qr2");
        CHECK(al != bl || memcmp(a, b, al) != 0, "trailing slash differs");
        free(a); free(b);
    }

    /* 2. The codes are the sizes the launcher's cards expect */
    {
        QrGrid g;
        CHECK(qr_encode_str(ABOUT_PROJECT_URL, &g) == 0 && g.size == 29, "project is version 3 (29x29)");
        char rep[256];
        snprintf(rep, sizeof rep, "%s/issues/new?template=compatibility.yml&version=%s", ABOUT_PROJECT_URL, HOMEPLUS_VERSION);
        CHECK(qr_encode_str(rep, &g) == 0 && g.size == 41, "report is version 6 (41x41)");
        uint8_t *png = NULL;
        size_t len = 0;
        CHECK(about_qr_png("report", NULL, NULL, &png, &len) == 0, "about report default HOMEPLUS_VERSION");
        CHECK(read_be32(png + 16) == (41 + 8) * 10, "report width is (41+8)*10");
        free(png);
    }

    /* 3. Version is URL-encoded as a single query parameter */
    {
        uint8_t *a = NULL, *b = NULL;
        size_t al = 0, bl = 0;
        CHECK(about_qr_png("report", "1.0&title=x #y", NULL, &a, &al) == 0, "encoded version");
        CHECK(qr_png_str(ABOUT_PROJECT_URL "/issues/new?template=compatibility.yml&version=1.0%26title%3Dx%20%23y", 10, &b, &bl) == 0, "expected encoded");
        CHECK(al == bl && memcmp(a, b, al) == 0, "version special chars percent-encoded");
        free(a); free(b);
    }

    /* as encodeURIComponent: ! * ' ( ) stay as they are */
    {
        uint8_t *a = NULL, *b = NULL;
        size_t al = 0, bl = 0;
        CHECK(about_qr_png("report", "1.0!*'()", NULL, &a, &al) == 0, "punctuation version");
        CHECK(qr_png_str(ABOUT_PROJECT_URL "/issues/new?template=compatibility.yml&version=1.0!*'()", 10, &b, &bl) == 0, "expected punctuation");
        CHECK(al == bl && memcmp(a, b, al) == 0, "! * ' ( ) not escaped");
        free(a); free(b);
    }

    /* 5. The forms the links name have the fields the links fill (.github/ISSUE_TEMPLATE) */
    {
        const struct { const char *file; const char *field; } want[] = {
            { "../.github/ISSUE_TEMPLATE/compatibility.yml", "  - type: input\n    id: version\n" },
            { "../.github/ISSUE_TEMPLATE/translation.yml", "  - type: input\n    id: language\n" },
            { "../.github/ISSUE_TEMPLATE/translation.yml", "  - type: input\n    id: version\n" },
        };
        for (size_t i = 0; i < sizeof want / sizeof want[0]; i++) {
            size_t len = 0;
            char *form = read_file_all(want[i].file, 65536, &len);
            if (!form) {
                char up[256];
                snprintf(up, sizeof up, "../%s", want[i].file);
                form = read_file_all(up, 65536, &len);
            }
            CHECK(form && strstr(form, want[i].field), want[i].file);
            free(form);
        }
    }

    /* 4. No other name gets a code */
    {
        const char *bad[] = {
            NULL, "", "keys", "Project", "project ", "report/", "__proto__",
            "constructor", "toString", "hasOwnProperty", ABOUT_PROJECT_URL, "https://example.com"
        };
        for (size_t i = 0; i < sizeof bad / sizeof bad[0]; i++) {
            uint8_t *png = (uint8_t *)0x1;
            size_t len = 99;
            CHECK(about_qr_png(bad[i], "1.2.3", "en", &png, &len) == -1, "disallowed name rejected");
            CHECK(png == NULL && len == 0, "outputs cleared on rejection");
        }
    }

    if (failures) {
        fprintf(stderr, "about_test: %d failures\n", failures);
        return 1;
    }
    printf("about_test: ok\n");
    return 0;
}

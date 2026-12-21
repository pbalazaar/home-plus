/* Unit tests for qr.{c,h}: the keys page's link, several versions, and the PNG. */
#include "qr.h"

#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); failures++; } \
} while (0)

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

/* Verify PNG structure, CRC32 of every chunk, IHDR fields, and inflate IDAT pixels. */
static void verify_qr_png(const uint8_t *png, size_t len, const QrGrid *grid, int scale)
{
    static const uint8_t SIG[8] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
    CHECK(len >= 45 && memcmp(png, SIG, 8) == 0, "valid PNG signature");
    int want_px = (grid->size + 8) * scale;
    CHECK(read_be32(png + 16) == (uint32_t)want_px, "PNG width matches (size+8)*scale");
    CHECK(read_be32(png + 20) == (uint32_t)want_px, "PNG height matches (size+8)*scale");
    CHECK(png[24] == 8 && png[25] == 0, "8-bit greyscale PNG");

    uint8_t *idat = NULL;
    size_t idat_len = 0;
    int saw_iend = 0;
    for (size_t at = 8; at + 12 <= len;) {
        uint32_t clen = read_be32(png + at);
        CHECK(clen <= len - at - 12, "chunk length in bounds");
        if (clen > len - at - 12) break;
        uLong calc = crc32(0L, Z_NULL, 0);
        calc = crc32(calc, png + at + 4, (uInt)(4 + clen));
        uint32_t stored = read_be32(png + at + 8 + clen);
        CHECK((uint32_t)calc == stored, "chunk CRC32 matches");
        if (memcmp(png + at + 4, "IDAT", 4) == 0) {
            uint8_t *next = realloc(idat, idat_len + clen);
            CHECK(next != NULL, "realloc idat");
            if (next) {
                idat = next;
                memcpy(idat + idat_len, png + at + 8, clen);
                idat_len += clen;
            }
        } else if (memcmp(png + at + 4, "IEND", 4) == 0) {
            saw_iend = 1;
        }
        at += 12 + clen;
    }
    CHECK(saw_iend && idat != NULL && idat_len > 0, "PNG has IDAT and IEND");

    size_t raw_len = (size_t)want_px * ((size_t)want_px + 1);
    uint8_t *raw = malloc(raw_len);
    CHECK(raw != NULL, "alloc raw");
    uLongf got_len = (uLongf)raw_len;
    CHECK(uncompress(raw, &got_len, idat, (uLong)idat_len) == Z_OK, "IDAT inflates");
    CHECK(got_len == raw_len, "inflated byte count matches");

    /* Check quiet zone is white (255) and every module matches grid */
    int mismatches = 0;
    for (int y = 0; y < want_px; y++) {
        size_t off = (size_t)y * ((size_t)want_px + 1);
        if (raw[off] != 0) mismatches++;
        int gy = (y / scale) - 4;
        for (int x = 0; x < want_px; x++) {
            int gx = (x / scale) - 4;
            uint8_t want = (gy >= 0 && gy < grid->size && gx >= 0 && gx < grid->size &&
                            grid->modules[gy * grid->size + gx]) ? 0 : 255;
            if (raw[off + 1 + (size_t)x] != want) mismatches++;
        }
    }
    CHECK(mismatches == 0, "every pixel in QR PNG matches grid and 4-module white margin");
    free(raw);
    free(idat);
}

/* FNV-1a over a code's modules, row by row */
static uint32_t modules_hash(const QrGrid *g)
{
    uint32_t h = 2166136261u;
    for (int i = 0; i < g->size * g->size; i++) h = (h ^ (g->modules[i] ? 1u : 0u)) * 16777619u;
    return h;
}

/* A code of each version, module for module: the data, the error correction and the mask chosen are all in the hash.
 * `repeat` letters of `fill`, or `text` as it is. */
static void test_every_module(void)
{
    static const struct { const char *text; char fill; int repeat, size; uint32_t hash; } codes[] = {
        { "hi", 0, 0, 21, 0x0eebef6fu },
        { NULL, 'b', 20, 25, 0x891be091u },
        { "https://github.com/pbalazaar/home-plus", 0, 0, 29, 0x841ecc5cu },
        { "http://192.168.1.23:40000/0123456789abcdef0123456789abcdef", 0, 0, 33, 0x8de1eec2u },
        { NULL, 'b', 70, 37, 0xf33f00b1u },
        { "https://github.com/pbalazaar/home-plus/issues/new?template=compatibility.yml&version=1.2.3", 0, 0, 41,
          0x1c790668u },
        { NULL, 'b', 100, 41, 0x279601e4u },
        { NULL, 'a', 122, 45, 0x2ef033dcu },
        { NULL, 'a', 124, 49, 0x1d3d9b08u },
        { NULL, 'b', 170, 53, 0xe80b9a97u },
        { NULL, 'x', 213, 57, 0x71ace1a3u },
    };
    for (size_t i = 0; i < sizeof codes / sizeof codes[0]; i++) {
        char text[214];
        if (codes[i].text) snprintf(text, sizeof text, "%s", codes[i].text);
        else {
            memset(text, codes[i].fill, (size_t)codes[i].repeat);
            text[codes[i].repeat] = '\0';
        }
        QrGrid g;
        CHECK(qr_encode_str(text, &g) == 0 && g.size == codes[i].size, "the version");
        CHECK(modules_hash(&g) == codes[i].hash, text);
    }
}

int main(void)
{
    /* Keys link (version 4: 33x33) */
    const char *link = "http://192.168.1.23:40000/0123456789abcdef0123456789abcdef";
    QrGrid g;
    CHECK(qr_encode_str(link, &g) == 0, "encode keys link");
    CHECK(g.size == 33, "version 4 => 33x33");
    CHECK(g.modules[0 * g.size + 0] == 1 && g.modules[0 * g.size + 6] == 1 &&
          g.modules[1 * g.size + 1] == 0 && g.modules[2 * g.size + 2] == 1,
          "finder pattern in top-left corner");

    uint8_t *png = NULL;
    size_t png_len = 0;
    CHECK(qr_png_str(link, 4, &png, &png_len) == 0, "qr_png scale 4");
    verify_qr_png(png, png_len, &g, 4);
    free(png);

    /* Version 1 (short text), Version 3 (project URL), Version 7 (version info blocks), Version 10 max (213 bytes) */
    CHECK(qr_encode_str("hi", &g) == 0 && g.size == 21, "version 1 => 21x21");
    CHECK(qr_encode_str("https://github.com/pbalazaar/home-plus", &g) == 0 && g.size == 29, "version 3 => 29x29");

    char v7[123];
    memset(v7, 'a', 122);
    v7[122] = '\0';
    CHECK(qr_encode(v7, 122, &g) == 0 && g.size == 45, "version 7 (122 B) => 45x45");
    CHECK(qr_png(v7, 122, 3, &png, &png_len) == 0, "qr_png version 7");
    verify_qr_png(png, png_len, &g, 3);
    free(png);

    char v8[125];
    memset(v8, 'a', 124);
    v8[124] = '\0';
    CHECK(qr_encode(v8, 124, &g) == 0 && g.size == 49, "version 8 (124 B) => 49x49");

    char maxbuf[214];
    memset(maxbuf, 'x', 213);
    maxbuf[213] = '\0';
    CHECK(qr_encode(maxbuf, 213, &g) == 0 && g.size == 57, "version 10 max (213 B) => 57x57");

    char over[300];
    memset(over, 'x', sizeof over);
    CHECK(qr_encode(over, 214, &g) == -1, "214 B rejected");
    CHECK(qr_encode(over, 300, &g) == -1, "300 B rejected");

    /* Distinct inputs produce distinct grids */
    QrGrid g1, g2;
    CHECK(qr_encode_str("https://github.com/pbalazaar/home-plus", &g1) == 0, "g1");
    CHECK(qr_encode_str("https://github.com/pbalazaar/home-plus/", &g2) == 0, "g2");
    CHECK(g1.size != g2.size || memcmp(g1.modules, g2.modules, (size_t)(g1.size * g1.size)) != 0,
          "different URLs differ");

    /* Empty string succeeds (version 1) */
    CHECK(qr_encode("", 0, &g) == 0 && g.size == 21, "empty string encodes as version 1");
    test_every_module();

    if (failures) {
        fprintf(stderr, "qr_test: %d failures\n", failures);
        return 1;
    }
    printf("qr_test: ok\n");
    return 0;
}

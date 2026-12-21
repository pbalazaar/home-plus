/* Unit tests for png.{c,h}: how bright part of a captured frame is, and what it refuses. */
#include "png.h"
#include "util.h"

#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static int failures = 0;

#define CHECK(cond, msg) do { \
    if (!(cond)) { fprintf(stderr, "FAIL %s:%d: %s\n", __FILE__, __LINE__, msg); failures++; } \
} while (0)

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
}

static uint8_t paeth(int a, int b, int c)
{
    int p = a + b - c;
    int pa = p - a; if (pa < 0) pa = -pa;
    int pb = p - b; if (pb < 0) pb = -pb;
    int pc = p - c; if (pc < 0) pc = -pc;
    if (pa <= pb && pa <= pc) return (uint8_t)a;
    return pb <= pc ? (uint8_t)b : (uint8_t)c;
}

static uint8_t *write_chunk(uint8_t *dst, const char type[4], const uint8_t *data, size_t len)
{
    put_be32(dst, (uint32_t)len);
    memcpy(dst + 4, type, 4);
    if (len > 0) memcpy(dst + 8, data, len);
    uLong crc = crc32(0L, Z_NULL, 0);
    crc = crc32(crc, dst + 4, (uInt)(4 + len));
    put_be32(dst + 8 + len, (uint32_t)crc);
    return dst + 12 + len;
}

typedef void (*PixelFn)(int x, int y, uint8_t out[4]);
typedef int (*FilterFn)(int y);

/* Test PNG encoder supporting all 5 row filters and RGB (bpp=3) / RGBA (bpp=4), matching tools/native-preview/png.js. */
static uint8_t *make_test_png(int w, int h, int bpp, PixelFn pix, FilterFn flt, size_t *out_len)
{
    size_t stride = (size_t)w * (size_t)bpp;
    uint8_t *plain = malloc((size_t)h * stride);
    uint8_t *raw = malloc((size_t)h * (stride + 1));
    for (int y = 0; y < h; y++) {
        for (int x = 0; x < w; x++) {
            uint8_t px[4] = { 0, 0, 0, 255 };
            pix(x, y, px);
            memcpy(plain + (size_t)y * stride + (size_t)x * (size_t)bpp, px, (size_t)bpp);
        }
    }
    for (int y = 0; y < h; y++) {
        int f = flt ? flt(y) : 0;
        uint8_t *dst = raw + (size_t)y * (stride + 1);
        dst[0] = (uint8_t)f;
        const uint8_t *cur = plain + (size_t)y * stride;
        const uint8_t *up = y > 0 ? plain + (size_t)(y - 1) * stride : NULL;
        for (size_t i = 0; i < stride; i++) {
            int a = i >= (size_t)bpp ? cur[i - (size_t)bpp] : 0;
            int b = up ? up[i] : 0;
            int c = (up && i >= (size_t)bpp) ? up[i - (size_t)bpp] : 0;
            uint8_t pred = 0;
            if (f == 1) pred = (uint8_t)a;
            else if (f == 2) pred = (uint8_t)b;
            else if (f == 3) pred = (uint8_t)((a + b) >> 1);
            else if (f == 4) pred = paeth(a, b, c);
            dst[1 + i] = (uint8_t)(cur[i] - pred);
        }
    }
    free(plain);

    uLongf clen = compressBound((uLong)((size_t)h * (stride + 1)));
    uint8_t *comp = malloc(clen);
    compress2(comp, &clen, raw, (uLong)((size_t)h * (stride + 1)), Z_DEFAULT_COMPRESSION);
    free(raw);

    size_t total = 8 + (12 + 13) + (12 + (size_t)clen) + 12;
    uint8_t *png = malloc(total);
    static const uint8_t SIG[8] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
    uint8_t ihdr[13] = { 0 };
    put_be32(ihdr, (uint32_t)w);
    put_be32(ihdr + 4, (uint32_t)h);
    ihdr[8] = 8;
    ihdr[9] = (uint8_t)(bpp == 4 ? 6 : 2);

    uint8_t *p = png;
    memcpy(p, SIG, 8); p += 8;
    p = write_chunk(p, "IHDR", ihdr, sizeof ihdr);
    p = write_chunk(p, "IDAT", comp, (size_t)clen);
    p = write_chunk(p, "IEND", NULL, 0);
    free(comp);
    *out_len = (size_t)(p - png);
    return png;
}

static void colour_pix(int x, int y, uint8_t out[4])
{
    out[0] = (uint8_t)((x * 37) % 256);
    out[1] = (uint8_t)((y * 53) % 256);
    out[2] = (uint8_t)((x * y) % 256);
    out[3] = 255;
}

static void half_pix(int x, int y, uint8_t out[4])
{
    (void)y;
    uint8_t v = x < 120 ? 255 : 0;
    out[0] = out[1] = out[2] = v;
    out[3] = 255;
}

static double expected_mean(int x0, int x1, int y0, int y1)
{
    double sum = 0.0;
    for (int y = y0; y < y1; y++) {
        for (int x = x0; x < x1; x++) {
            uint8_t p[4];
            colour_pix(x, y, p);
            sum += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
        }
    }
    return sum / (double)((x1 - x0) * (y1 - y0));
}

static int g_fixed_filter = 0;
static int filter_fixed(int y) { (void)y; return g_fixed_filter; }
static int filter_cycle(int y) { return y % 5; }

int main(void)
{
    /* 1. The TV's real C3 black frame (DISPLAY, 160x90) is black */
    const char *c3_b64 =
        "iVBORw0KGgoAAAANSUhEUgAAAKAAAABaCAIAAACwpMoFAAAA1ElEQVR4Xu3QAQ0AAADCoPdPbQ8HESgMGDBgwIABAwYMGDBgwIABAwYM"
        "GDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYM"
        "GDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYMGDBgwIABAwYM"
        "GDBgwICBn4EBqRoAAc4hum0AAAAASUVORK5CYII=";
    uint8_t c3_black[512];
    size_t c3_len = 0;
    CHECK(base64_decode(c3_b64, c3_black, sizeof c3_black, &c3_len) == 0, "decode C3_BLACK base64");
    double luma = -1.0;
    char err[128] = "";
    CHECK(png_brightness(c3_black, c3_len, &luma, err, sizeof err) == 0, "C3_BLACK decodes");
    CHECK(luma == 0.0, "C3_BLACK luma is 0");

    /* 2. Rows filtered every way PNG has (0..4, mixed, and RGBA) */
    double want = expected_mean(0, 160, 0, 90);
    for (int f = 0; f <= 4; f++) {
        g_fixed_filter = f;
        size_t len = 0;
        uint8_t *buf = make_test_png(160, 90, 3, colour_pix, filter_fixed, &len);
        CHECK(png_brightness(buf, len, &luma, err, sizeof err) == 0, "filter f decodes");
        CHECK(fabs(luma - want) < 1e-6, "filter f luma matches");
        free(buf);
    }
    {
        size_t len = 0;
        uint8_t *buf = make_test_png(160, 90, 3, colour_pix, filter_cycle, &len);
        CHECK(png_brightness(buf, len, &luma, err, sizeof err) == 0, "mixed filters decode");
        CHECK(fabs(luma - want) < 1e-6, "mixed filters luma matches");
        free(buf);
    }
    {
        size_t len = 0;
        uint8_t *buf = make_test_png(160, 90, 4, colour_pix, filter_cycle, &len);
        CHECK(png_brightness(buf, len, &luma, err, sizeof err) == 0, "RGBA decodes");
        CHECK(fabs(luma - want) < 1e-6, "RGBA luma matches");
        free(buf);
    }

    /* 3. Only the fractional ROI asked for counts */
    {
        size_t len = 0;
        uint8_t *buf = make_test_png(160, 90, 3, colour_pix, filter_cycle, &len);
        CHECK(png_brightness_roi(buf, len, 0.75, 0.04, 0.98, 0.93, &luma, err, sizeof err) == 0, "ROI decodes");
        CHECK(fabs(luma - expected_mean(120, 157, 3, 84)) < 1e-6, "ROI luma matches");
        free(buf);
    }
    {
        size_t len = 0;
        uint8_t *buf = make_test_png(160, 90, 3, half_pix, NULL, &len);
        CHECK(png_brightness_roi(buf, len, 0.75, 0.0, 1.0, 1.0, &luma, err, sizeof err) == 0, "half ROI decodes");
        CHECK(luma == 0.0, "white beside it, black in ROI");
        free(buf);
    }

    /* 4. Non-PNG, unsupported depth/color, and truncated PNG are refused */
    {
        const char *junk = "a frame of the video";
        err[0] = '\0';
        CHECK(png_brightness((const uint8_t *)junk, strlen(junk), &luma, err, sizeof err) == -1, "non-PNG fails");
        CHECK(strstr(err, "not a PNG") != NULL, "non-PNG message");

        uint8_t grey16[512];
        memcpy(grey16, c3_black, c3_len);
        grey16[24] = 16;
        err[0] = '\0';
        CHECK(png_brightness(grey16, c3_len, &luma, err, sizeof err) == -1, "16-bit PNG fails");
        CHECK(strstr(err, "doesn't read") != NULL, "unsupported depth message");

        err[0] = '\0';
        CHECK(png_brightness(c3_black, 60, &luma, err, sizeof err) == -1, "truncated PNG fails");
        CHECK(strcmp(err, "unexpected end of file") == 0, "truncated error message, as Node's zlib");
    }

    /* 5. As png.c reads it: no IEND is needed, and a last chunk that says more than is there
     * gives what there is */
    {
        size_t len = 0;
        uint8_t *buf = make_test_png(160, 90, 3, colour_pix, filter_cycle, &len);
        CHECK(png_brightness(buf, len - 12, &luma, err, sizeof err) == 0 && fabs(luma - want) < 1e-6,
              "no IEND");
        CHECK(png_brightness(buf, len - 14, &luma, err, sizeof err) == 0 && fabs(luma - want) < 1e-6,
              "the IDAT's checksum cut off");
        free(buf);
    }

    if (failures) {
        fprintf(stderr, "png_test: %d failures\n", failures);
        return 1;
    }
    printf("png_test: ok\n");
    return 0;
}

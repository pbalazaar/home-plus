/* Home+ native service: minimal 8-bit RGB/RGBA PNG brightness reader (service/png.js). */
#include "png.h"

#include <math.h>
#include <stdarg.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>
#include <zlib.h>

#define PNG_MAX_DIM 16384u

static uint32_t read_be32(const uint8_t *p)
{
    return ((uint32_t)p[0] << 24) | ((uint32_t)p[1] << 16) | ((uint32_t)p[2] << 8) | (uint32_t)p[3];
}

static void set_err(char *err, size_t cap, const char *fmt, ...)
{
    if (!err || cap == 0) return;
    va_list ap;
    va_start(ap, fmt);
    vsnprintf(err, cap, fmt, ap);
    va_end(ap);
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

int png_brightness_roi(const uint8_t *png, size_t len,
                       double x0, double y0, double x1, double y1,
                       double *out_luma, char *err, size_t err_cap)
{
    if (!out_luma) return -1;
    *out_luma = 0.0;
    if (!png || len < 33 || read_be32(png) != 0x89504e47u || memcmp(png + 12, "IHDR", 4) != 0) {
        set_err(err, err_cap, "not a PNG");
        return -1;
    }

    uint32_t w = read_be32(png + 16);
    uint32_t h = read_be32(png + 20);
    uint8_t depth = png[24];
    uint8_t color = png[25];
    uint8_t interlace = png[28];
    uint32_t bpp = (color == 2) ? 3u : (color == 6) ? 4u : 0u;
    if (depth != 8 || bpp == 0 || interlace != 0) {
        set_err(err, err_cap, "a PNG it doesn't read (depth %u, colour type %u, interlace %u)",
                (unsigned)depth, (unsigned)color, (unsigned)interlace);
        return -1;
    }
    if (w > PNG_MAX_DIM || h > PNG_MAX_DIM) {
        set_err(err, err_cap, "a PNG with invalid dimensions (%ux%u)", (unsigned)w, (unsigned)h);
        return -1;
    }

    size_t stride = (size_t)w * bpp;
    size_t raw_need = (size_t)h * (stride + 1);
    uint8_t *raw = malloc(raw_need ? raw_need : 1);
    if (!raw) {
        set_err(err, err_cap, "out of memory");
        return -1;
    }

    z_stream zs;
    memset(&zs, 0, sizeof zs);
    if (inflateInit(&zs) != Z_OK) {
        free(raw);
        set_err(err, err_cap, "zlib init failed");
        return -1;
    }
    zs.next_out = raw;
    zs.avail_out = (uInt)raw_need;

    int zrc = Z_OK;
    uint8_t sink[64];
    for (size_t at = 8; at + 8 <= len;) {
        uint32_t clen = read_be32(png + at);
        const uint8_t *kind = png + at + 4;
        const uint8_t *cdata = png + at + 8;
        size_t have = len - at - 8; /* a chunk that runs past the end gives what's there */
        if (clen < have) have = clen;
        if (memcmp(kind, "IDAT", 4) == 0) {
            zs.next_in = (Bytef *)cdata;
            zs.avail_in = (uInt)have;
            while (zrc != Z_STREAM_END) {
                if (zs.avail_out == 0) {
                    zs.next_out = sink;
                    zs.avail_out = sizeof sink;
                }
                uInt before_in = zs.avail_in;
                uInt before_out = zs.avail_out;
                zrc = inflate(&zs, Z_NO_FLUSH);
                if (zrc == Z_BUF_ERROR && before_in == 0) {
                    zrc = Z_OK;
                    break;
                }
                if (zrc != Z_OK && zrc != Z_STREAM_END) {
                    /* as Node's inflateSync says it */
                    set_err(err, err_cap, "%s", zrc == Z_NEED_DICT ? "Missing dictionary"
                            : zs.msg ? zs.msg : "unexpected end of file");
                    inflateEnd(&zs);
                    free(raw);
                    return -1;
                }
                if (zs.avail_in == 0 && zs.avail_out > 0) break;
                if (zs.avail_in == before_in && zs.avail_out == before_out) break;
            }
        } else if (memcmp(kind, "IEND", 4) == 0) {
            break;
        }
        if (clen > len - at - 8) break;
        at += 12 + (size_t)clen;
    }

    size_t inflated = (size_t)zs.total_out;
    inflateEnd(&zs);
    if (zrc != Z_STREAM_END || inflated < raw_need) {
        free(raw);
        set_err(err, err_cap, zrc != Z_STREAM_END ? "unexpected end of file" : "a PNG cut short");
        return -1;
    }

    int left = (int)floor(x0 * (double)w);
    int right = (int)ceil(x1 * (double)w);
    int top = (int)floor(y0 * (double)h);
    int bottom = (int)ceil(y1 * (double)h);
    if (left < 0) left = 0;
    if (right > (int)w) right = (int)w;
    if (top < 0) top = 0;
    if (bottom > (int)h) bottom = (int)h;

    double sum = 0.0;
    size_t count = 0;
    for (int y = 0; y < bottom; y++) {
        size_t at = (size_t)y * (stride + 1) + 1;
        size_t up = at - stride - 1;
        uint8_t filter = raw[at - 1];
        if (filter > 4) {
            free(raw);
            set_err(err, err_cap, "a PNG row with filter %u", (unsigned)filter);
            return -1;
        }
        if (filter != 0) {
            for (size_t i = 0; i < stride; i++) {
                int a = i >= bpp ? raw[at + i - bpp] : 0;
                int b = y > 0 ? raw[up + i] : 0;
                int c = (y > 0 && i >= bpp) ? raw[up + i - bpp] : 0;
                uint8_t pred = 0;
                switch (filter) {
                case 1: pred = (uint8_t)a; break;
                case 2: pred = (uint8_t)b; break;
                case 3: pred = (uint8_t)((a + b) >> 1); break;
                case 4: pred = paeth(a, b, c); break;
                default: break;
                }
                raw[at + i] = (uint8_t)(raw[at + i] + pred);
            }
        }
        if (y >= top) {
            for (int x = left; x < right; x++) {
                const uint8_t *p = raw + at + (size_t)x * bpp;
                sum += 0.299 * p[0] + 0.587 * p[1] + 0.114 * p[2];
                count++;
            }
        }
    }

    free(raw);
    *out_luma = count ? (sum / (double)count) : 0.0;
    return 0;
}

int png_brightness(const uint8_t *png, size_t len,
                   double *out_luma, char *err, size_t err_cap)
{
    return png_brightness_roi(png, len, 0.0, 0.0, 1.0, 1.0, out_luma, err, err_cap);
}

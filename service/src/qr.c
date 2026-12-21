/* Home+ native service: QR code encoder + 8-bit greyscale PNG writer (service/qr.js parity).
 * Byte mode, error correction M, versions 1-10 (up to 213 UTF-8 bytes), after Project Nayuki's
 * QR Code generator (MIT). */
#include "qr.h"

#include <stdlib.h>
#include <string.h>
#include <zlib.h>

static const int ECC_PER_BLOCK[11] = { 0, 10, 16, 26, 18, 24, 16, 18, 22, 22, 26 };
static const int BLOCKS[11]        = { 0,  1,  1,  1,  2,  2,  4,  4,  4,  5,  5 };

static int raw_modules(int ver)
{
    int n = (16 * ver + 128) * ver + 64;
    if (ver >= 2) {
        int align = ver / 7 + 2;
        n -= (25 * align - 10) * align - 55;
        if (ver >= 7) n -= 36;
    }
    return n;
}

static int data_codewords(int ver)
{
    return raw_modules(ver) / 8 - ECC_PER_BLOCK[ver] * BLOCKS[ver];
}

/* Reed-Solomon multiplication over GF(2^8), modulo x^8 + x^4 + x^3 + x^2 + 1 (0x11d). */
static uint8_t gf_mul(uint8_t x, uint8_t y)
{
    unsigned z = 0;
    for (int i = 7; i >= 0; i--) {
        z = (z << 1) ^ ((z >> 7) * 0x11du);
        z ^= ((unsigned)((y >> i) & 1u)) * (unsigned)x;
    }
    return (uint8_t)z;
}

static void rs_divisor(int degree, uint8_t *div)
{
    memset(div, 0, (size_t)degree);
    div[degree - 1] = 1;
    uint8_t root = 1;
    for (int i = 0; i < degree; i++) {
        for (int j = 0; j < degree; j++) {
            div[j] = gf_mul(div[j], root);
            if (j + 1 < degree) div[j] ^= div[j + 1];
        }
        root = gf_mul(root, 0x02);
    }
}

static void rs_remainder(const uint8_t *data, int data_len, const uint8_t *div, int degree, uint8_t *rem)
{
    memset(rem, 0, (size_t)degree);
    for (int k = 0; k < data_len; k++) {
        uint8_t factor = data[k] ^ rem[0];
        if (degree > 1) memmove(rem, rem + 1, (size_t)(degree - 1));
        rem[degree - 1] = 0;
        for (int i = 0; i < degree; i++) rem[i] ^= gf_mul(div[i], factor);
    }
}

typedef struct {
    uint8_t bytes[256]; /* max data_codewords(10) = 216 */
    int bit_len;
} BitBuf;

static void bb_put(BitBuf *bb, unsigned val, int nbits)
{
    for (int i = nbits - 1; i >= 0; i--) {
        if ((val >> i) & 1u) bb->bytes[bb->bit_len >> 3] |= (uint8_t)(1u << (7 - (bb->bit_len & 7)));
        bb->bit_len++;
    }
}

static int build_codewords(const uint8_t *bytes, size_t len, int *out_ver, uint8_t *out, int *out_len)
{
    int ver = 1;
    while (ver <= 10) {
        int need = 4 + (ver < 10 ? 8 : 16) + (int)len * 8;
        if (len <= 255 && need <= data_codewords(ver) * 8) break;
        ver++;
    }
    if (ver > 10) return -1;

    BitBuf bb;
    memset(&bb, 0, sizeof bb);
    bb_put(&bb, 4, 4); /* byte mode */
    bb_put(&bb, (unsigned)len, ver < 10 ? 8 : 16);
    for (size_t i = 0; i < len; i++) bb_put(&bb, bytes[i], 8);

    int cap = data_codewords(ver) * 8;
    int term = cap - bb.bit_len;
    if (term > 4) term = 4;
    bb_put(&bb, 0, term);
    bb_put(&bb, 0, (8 - (bb.bit_len % 8)) % 8);
    for (unsigned pad = 0xec; bb.bit_len < cap; pad ^= 0xec ^ 0x11) bb_put(&bb, pad, 8);

    int nblocks = BLOCKS[ver];
    int ecc = ECC_PER_BLOCK[ver];
    int raw = raw_modules(ver) / 8;
    int nshort = nblocks - (raw % nblocks);
    int short_len = raw / nblocks;

    uint8_t div[32];
    rs_divisor(ecc, div);

    /* Max blocks = 5, max block length = short_len + 1 <= 70. */
    uint8_t blocks[5][80];
    int block_len = short_len + 1;
    for (int i = 0, k = 0; i < nblocks; i++) {
        int dlen = short_len - ecc + (i < nshort ? 0 : 1);
        memcpy(blocks[i], bb.bytes + k, (size_t)dlen);
        k += dlen;
        uint8_t rem[32];
        rs_remainder(blocks[i], dlen, div, ecc, rem);
        int pos = dlen;
        if (i < nshort) blocks[i][pos++] = 0;
        memcpy(blocks[i] + pos, rem, (size_t)ecc);
    }

    int n = 0;
    for (int i = 0; i < block_len; i++) {
        for (int j = 0; j < nblocks; j++) {
            if (i != short_len - ecc || j >= nshort) out[n++] = blocks[j][i];
        }
    }
    *out_ver = ver;
    *out_len = n;
    return 0;
}

static int mask_bit(int m, int x, int y)
{
    switch (m) {
    case 0: return ((x + y) % 2) == 0;
    case 1: return (y % 2) == 0;
    case 2: return (x % 3) == 0;
    case 3: return ((x + y) % 3) == 0;
    case 4: return ((x / 3 + y / 2) % 2) == 0;
    case 5: return (((x * y) % 2) + ((x * y) % 3)) == 0;
    case 6: return ((((x * y) % 2) + ((x * y) % 3)) % 2) == 0;
    case 7: return ((((x + y) % 2) + ((x * y) % 3)) % 2) == 0;
    default: return 0;
    }
}

static void set_fixed(uint8_t *grid, uint8_t *fixed, int size, int x, int y, int dark)
{
    grid[y * size + x] = (uint8_t)(dark ? 1 : 0);
    fixed[y * size + x] = 1;
}

static void draw_format(uint8_t *grid, uint8_t *fixed, int size, int mask)
{
    /* Level M = 0, mask = 0..7, BCH(15, 5) with generator 0x537, XOR 0x5412. */
    unsigned d = (unsigned)mask;
    unsigned r = d;
    for (int i = 0; i < 10; i++) r = (r << 1) ^ ((r >> 9) * 0x537u);
    unsigned bits = ((d << 10) | r) ^ 0x5412u;

    for (int i = 0; i <= 5; i++) set_fixed(grid, fixed, size, 8, i, (bits >> i) & 1u);
    set_fixed(grid, fixed, size, 8, 7, (bits >> 6) & 1u);
    set_fixed(grid, fixed, size, 8, 8, (bits >> 7) & 1u);
    set_fixed(grid, fixed, size, 7, 8, (bits >> 8) & 1u);
    for (int i = 9; i < 15; i++) set_fixed(grid, fixed, size, 14 - i, 8, (bits >> i) & 1u);
    for (int i = 0; i < 8; i++) set_fixed(grid, fixed, size, size - 1 - i, 8, (bits >> i) & 1u);
    for (int i = 8; i < 15; i++) set_fixed(grid, fixed, size, 8, size - 15 + i, (bits >> i) & 1u);
    set_fixed(grid, fixed, size, 8, size - 8, 1);
}

int qr_encode(const char *text, size_t len, QrGrid *out)
{
    if (!out || (!text && len > 0)) return -1;

    uint8_t cw[400];
    int ver = 0, cw_len = 0;
    if (build_codewords((const uint8_t *)(text ? text : ""), len, &ver, cw, &cw_len) != 0) return -1;

    int size = ver * 4 + 17;
    uint8_t grid[QR_MAX_SIZE * QR_MAX_SIZE];
    uint8_t fixed[QR_MAX_SIZE * QR_MAX_SIZE];
    memset(grid, 0, sizeof grid);
    memset(fixed, 0, sizeof fixed);

    /* Timing patterns */
    for (int i = 0; i < size; i++) {
        set_fixed(grid, fixed, size, 6, i, (i % 2) == 0);
        set_fixed(grid, fixed, size, i, 6, (i % 2) == 0);
    }
    /* Finders with separators */
    const int finders[3][2] = { { 3, 3 }, { size - 4, 3 }, { 3, size - 4 } };
    for (int f = 0; f < 3; f++) {
        int cx = finders[f][0], cy = finders[f][1];
        for (int dy = -4; dy <= 4; dy++) {
            for (int dx = -4; dx <= 4; dx++) {
                int x = cx + dx, y = cy + dy;
                int ax = dx < 0 ? -dx : dx, ay = dy < 0 ? -dy : dy;
                int d = ax > ay ? ax : ay;
                if (x >= 0 && x < size && y >= 0 && y < size) {
                    set_fixed(grid, fixed, size, x, y, d != 2 && d != 4);
                }
            }
        }
    }
    /* Alignment patterns */
    if (ver > 1) {
        int n = ver / 7 + 2;
        int denom = n * 2 - 2;
        int step = ((ver * 4 + 4 + denom - 1) / denom) * 2;
        int pos[8];
        pos[0] = 6;
        for (int k = n - 1, p = size - 7; k >= 1; k--, p -= step) pos[k] = p;
        for (int i = 0; i < n; i++) {
            for (int j = 0; j < n; j++) {
                if ((i == 0 && j == 0) || (i == 0 && j == n - 1) || (i == n - 1 && j == 0)) continue;
                int ax = pos[i], ay = pos[j];
                for (int dy = -2; dy <= 2; dy++) {
                    for (int dx = -2; dx <= 2; dx++) {
                        int adx = dx < 0 ? -dx : dx, ady = dy < 0 ? -dy : dy;
                        int d = adx > ady ? adx : ady;
                        set_fixed(grid, fixed, size, ax + dx, ay + dy, d != 1);
                    }
                }
            }
        }
    }
    draw_format(grid, fixed, size, 0);
    if (ver >= 7) {
        unsigned r = (unsigned)ver;
        for (int i = 0; i < 12; i++) r = (r << 1) ^ ((r >> 11) * 0x1f25u);
        unsigned bits = ((unsigned)ver << 12) | r;
        for (int i = 0; i < 18; i++) {
            int dark = (int)((bits >> i) & 1u);
            int a = size - 11 + (i % 3), b = i / 3;
            set_fixed(grid, fixed, size, a, b, dark);
            set_fixed(grid, fixed, size, b, a, dark);
        }
    }

    /* Data bits zigzagging upward/downward in two-module columns from the right */
    int bit_idx = 0;
    for (int right = size - 1; right >= 1; right -= 2) {
        if (right == 6) right = 5;
        for (int v = 0; v < size; v++) {
            for (int j = 0; j < 2; j++) {
                int x = right - j;
                int y = (((right + 1) & 2) == 0) ? (size - 1 - v) : v;
                if (!fixed[y * size + x] && bit_idx < cw_len * 8) {
                    grid[y * size + x] = (uint8_t)((cw[bit_idx >> 3] >> (7 - (bit_idx & 7))) & 1u);
                    bit_idx++;
                }
            }
        }
    }

    /* Evaluate all 8 masks with the same simplified penalty as service/qr.js */
    uint8_t best_grid[QR_MAX_SIZE * QR_MAX_SIZE];
    int best_score = 0, best_mask = -1;
    for (int m = 0; m < 8; m++) {
        uint8_t g[QR_MAX_SIZE * QR_MAX_SIZE];
        int score = 0, dark_n = 0;
        for (int y = 0; y < size; y++) {
            for (int x = 0; x < size; x++) {
                int idx = y * size + x;
                uint8_t v = (!fixed[idx] && mask_bit(m, x, y)) ? (uint8_t)!grid[idx] : grid[idx];
                g[idx] = v;
                if (v) dark_n++;
            }
        }
        for (int y = 0; y < size - 1; y++) {
            for (int x = 0; x < size - 1; x++) {
                uint8_t c = g[y * size + x];
                if (c == g[y * size + x + 1] && c == g[(y + 1) * size + x] && c == g[(y + 1) * size + x + 1]) {
                    score += 3;
                }
            }
        }
        for (int a = 0; a < size; a++) {
            /* Row a */
            int run = 1;
            for (int k = 1; k <= size; k++) {
                if (k < size && g[a * size + k] == g[a * size + k - 1]) { run++; continue; }
                if (run >= 5) score += run - 2;
                run = 1;
            }
            /* Column a */
            run = 1;
            for (int k = 1; k <= size; k++) {
                if (k < size && g[k * size + a] == g[(k - 1) * size + a]) { run++; continue; }
                if (run >= 5) score += run - 2;
                run = 1;
            }
        }
        int total = size * size;
        int diff = dark_n * 20 - total * 10;
        if (diff < 0) diff = -diff;
        score += (diff / total) * 10;
        if (best_mask < 0 || score < best_score) {
            best_score = score;
            best_mask = m;
            memcpy(best_grid, g, (size_t)total);
        }
    }

    memcpy(out->modules, best_grid, (size_t)(size * size));
    draw_format(out->modules, fixed, size, best_mask);
    out->size = size;
    return 0;
}

static void put_be32(uint8_t *p, uint32_t v)
{
    p[0] = (uint8_t)(v >> 24);
    p[1] = (uint8_t)(v >> 16);
    p[2] = (uint8_t)(v >> 8);
    p[3] = (uint8_t)v;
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

int qr_png(const char *text, size_t len, int scale, uint8_t **out_png, size_t *out_len)
{
    if (!out_png || !out_len) return -1;
    *out_png = NULL;
    *out_len = 0;
    if (scale <= 0) scale = 10;

    QrGrid grid;
    if (qr_encode(text, len, &grid) != 0) return -1;

    int n = grid.size + 8;
    int px = n * scale;
    size_t row_stride = (size_t)px + 1;
    size_t raw_len = (size_t)px * row_stride;
    uint8_t *raw = malloc(raw_len);
    if (!raw) return -1;

    for (int y = 0; y < px; y++) {
        uint8_t *row = raw + (size_t)y * row_stride;
        row[0] = 0; /* filter: None */
        memset(row + 1, 255, (size_t)px);
        int gy = (y / scale) - 4;
        if (gy >= 0 && gy < grid.size) {
            for (int x = 0; x < px; x++) {
                int gx = (x / scale) - 4;
                if (gx >= 0 && gx < grid.size && grid.modules[gy * grid.size + gx]) {
                    row[x + 1] = 0;
                }
            }
        }
    }

    uLongf comp_len = compressBound((uLong)raw_len);
    uint8_t *comp = malloc(comp_len);
    if (!comp) {
        free(raw);
        return -1;
    }
    int zrc = compress2(comp, &comp_len, raw, (uLong)raw_len, Z_DEFAULT_COMPRESSION);
    free(raw);
    if (zrc != Z_OK) {
        free(comp);
        return -1;
    }

    /* 8 sig + (12+13) IHDR + (12+comp_len) IDAT + 12 IEND */
    size_t total = 8 + (12 + 13) + (12 + (size_t)comp_len) + 12;
    uint8_t *png = malloc(total);
    if (!png) {
        free(comp);
        return -1;
    }

    static const uint8_t SIG[8] = { 0x89, 0x50, 0x4e, 0x47, 0x0d, 0x0a, 0x1a, 0x0a };
    uint8_t ihdr[13];
    memset(ihdr, 0, sizeof ihdr);
    put_be32(ihdr, (uint32_t)px);
    put_be32(ihdr + 4, (uint32_t)px);
    ihdr[8] = 8; /* 8-bit greyscale (color type 0) */

    uint8_t *p = png;
    memcpy(p, SIG, 8);
    p += 8;
    p = write_chunk(p, "IHDR", ihdr, sizeof ihdr);
    p = write_chunk(p, "IDAT", comp, (size_t)comp_len);
    p = write_chunk(p, "IEND", NULL, 0);
    free(comp);

    *out_png = png;
    *out_len = (size_t)(p - png);
    return 0;
}

int qr_encode_str(const char *text, QrGrid *out)
{
    if (!text) return -1;
    return qr_encode(text, strlen(text), out);
}

int qr_png_str(const char *text, int scale, uint8_t **out_png, size_t *out_len)
{
    if (!text) return -1;
    return qr_png(text, strlen(text), scale, out_png, out_len);
}

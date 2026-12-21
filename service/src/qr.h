/* Home+ native service: QR code encoder (Byte mode, EC level M, versions 1-10,
 * up to 213 UTF-8 bytes; after Project Nayuki, MIT) + 8-bit greyscale PNG writer. */
#ifndef HOMEPLUS_SVC_QR_H
#define HOMEPLUS_SVC_QR_H

#include <stddef.h>
#include <stdint.h>

/* Version 10 = 10 * 4 + 17 = 57 modules per side (up to 213 UTF-8 bytes at EC level M). */
#define QR_MAX_SIZE 57

typedef struct {
    int size;                                   /* 21..57 (version * 4 + 17) */
    uint8_t modules[QR_MAX_SIZE * QR_MAX_SIZE]; /* 1 = dark, 0 = light, row-major [y * size + x] */
} QrGrid;

/* Encodes raw bytes (UTF-8) into a QR module grid.
 * Returns 0 on success, -1 if input exceeds version 10 capacity (>213 bytes) or invalid args. */
int qr_encode(const char *text, size_t len, QrGrid *out);

/* Encodes raw bytes as an 8-bit greyscale PNG with 4-module white quiet zone and `scale` px/module
 * (scale <= 0 defaults to 10). On success sets *out_png (caller frees) and *out_len, returns 0. */
int qr_png(const char *text, size_t len, int scale, uint8_t **out_png, size_t *out_len);

/* Convenience wrappers for NUL-terminated strings. */
int qr_encode_str(const char *text, QrGrid *out);
int qr_png_str(const char *text, int scale, uint8_t **out_png, size_t *out_len);

#endif /* HOMEPLUS_SVC_QR_H */

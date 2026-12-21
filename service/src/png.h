/* Home+ native service: minimal 8-bit RGB/RGBA PNG brightness reader (service/png.js parity).
 * Used by overlay capture to detect black/DRM video frames behind the Control Center panel. */
#ifndef HOMEPLUS_SVC_PNG_H
#define HOMEPLUS_SVC_PNG_H

#include <stddef.h>
#include <stdint.h>

/* Computes mean Rec.601 luma (0..255) over fractional ROI [x0..x1, y0..y1] of an
 * 8-bit RGB (color type 2) or RGBA (color type 6) non-interlaced PNG.
 * Returns 0 on success (writing *out_luma), or -1 on invalid/unsupported/truncated PNG
 * (writing a diagnostic message to err if provided). */
int png_brightness_roi(const uint8_t *png, size_t len,
                       double x0, double y0, double x1, double y1,
                       double *out_luma, char *err, size_t err_cap);

/* Full-frame mean luma (x0=0, y0=0, x1=1, y1=1). */
int png_brightness(const uint8_t *png, size_t len,
                   double *out_luma, char *err, size_t err_cap);

#endif /* HOMEPLUS_SVC_PNG_H */

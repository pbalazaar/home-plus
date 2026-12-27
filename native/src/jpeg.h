/* Home+ native: a JPEG read by the TV's own libjpeg-turbo (libjpeg.so.62), faster than stb_image does:
 * it can make a picture smaller while it decodes it, and hands it over a row at a time, so a large one is
 * never whole in memory. Home+ does without it too: a picture jpeg_open() doesn't take, or one that goes
 * wrong on the way, is stb_image's (net.c). */
#ifndef HOMEPLUS_JPEG_H
#define HOMEPLUS_JPEG_H

#include <stddef.h>

typedef struct {
    int w, h;     /* the size it's read at */
    size_t holds; /* what the library keeps of it meanwhile, bytes, beside a few rows */
} Jpeg;

/* Reads a JPEG's header (data stays the caller's, until jpeg_close), to be read at the smallest size the
 * library makes of it that's no smaller than w x h. NULL: there's no library, or it isn't one for it. */
Jpeg *jpeg_open(const unsigned char *data, size_t len, int w, int h);
/* The next of its rows, top to bottom, as w RGBA pixels (opaque). 0: the file is broken, or there's no
 * memory for it; there are no more rows then. */
int jpeg_row(Jpeg *j, unsigned char *rgba);
void jpeg_close(Jpeg *j);

#endif

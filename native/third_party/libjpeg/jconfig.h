/* Home+'s own, not libjpeg-turbo's: the build of a libjpeg writes this file, and its headers read it.
 * The TVs have libjpeg.so.62, so the structures here are laid out as in its version 62 (libjpeg 6b's).
 * The library refuses a caller whose version or whose structure's size isn't its own
 * (jpeg_CreateDecompress), so another one is never taken for it. The rest of what a build writes here is
 * for compiling the library itself. */
#define JPEG_LIB_VERSION 62

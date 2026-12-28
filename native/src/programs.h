/* Home+ native: the shader programs' compiled form, kept for the next start (render.c makes them). One file beside the
 * API token: the launcher reads it, and the service writes it (POST /api/shaders), as the launcher can't write there.
 * It's only ever a shortcut: with no file, another driver's, an older Home+'s or a broken one, they're compiled. */
#ifndef HOMEPLUS_PROGRAMS_H
#define HOMEPLUS_PROGRAMS_H

#include <stddef.h>
#include <stdint.h>

#define PROGRAMS_MAX (1024 * 1024) /* the whole file: a larger one is neither made nor read (the service's SHADERS_MAX) */
#define PROGRAMS_N 16              /* programs in it, at most */
#define PROGRAMS_TRIES 3           /* so often were they refused, or did Home+ not live to say: then it's left alone */

typedef struct {
    uint32_t format, len; /* the driver's name for its format; 0 bytes: there's none */
    const unsigned char *data;
} SavedProgram;

/* FNV-1a, on from h (0: a new one) */
uint64_t programs_hash(uint64_t h, const void *p, size_t n);

/* Reads the file, if it's whole and key's (what the programs depend on: their source and the driver), and leaves a mark in
 * /tmp until programs_settled(): a driver that crashes on what it once gave out would end each start of Home+ otherwise.
 * 1: there are programs to try. n: how many Home+ has. */
int programs_open(uint64_t key, int n);
/* One of them (0: it isn't there). Good until programs_settled(). */
int programs_get(int i, SavedProgram *out);
/* The driver wouldn't take one of them */
void programs_refused(void);
/* Whether they're to be saved: there were none to try, or the driver refused one. Not once the file says to leave it alone. */
int programs_wanted(void);
/* The start went well as far as they go: lets go of the file's memory, and the mark */
void programs_settled(void);
/* The file to save, malloc'd (NULL: no memory, or too large). */
unsigned char *programs_pack(const SavedProgram *p, int n, size_t *len);

#endif

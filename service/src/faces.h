/* Home+'s service: a person's own picture (people.h), which a phone cuts to a small square and sends with their name: a JPEG
 * beside config.json, face-<id>.jpg. config.json has its version, which is in its address: another picture, another address. */
#ifndef HOMEPLUS_SVC_FACES_H
#define HOMEPLUS_SVC_FACES_H

#include <stddef.h>
#include <stdint.h>

#include "lang.h"

#define FACE_SIDE  256             /* what the phone makes: the launcher draws one 224 wide at most */
#define FACE_BYTES (96 * 1024)

/* A picture in a form is base64 text. text "": none was chosen, and *jpeg is NULL. Else the bytes (the caller frees them), or why
 * not (the caller frees it). */
LangProblem *face_read_form(const char *text, uint8_t **jpeg, size_t *len);
/* version: the first 16 hex digits of its SHA-1. 0, or -1: it couldn't be written */
int face_save(const char *id, const uint8_t *jpeg, size_t len, char version[17]);
/* The file, if it's still that version; NULL if not. The caller frees it. */
uint8_t *face_load(const char *id, const char *version, size_t *len);
void face_gone(const char *id);

#endif /* HOMEPLUS_SVC_FACES_H */

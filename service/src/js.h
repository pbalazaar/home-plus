/* JSON values and texts read as the JavaScript this service was written from read them. */
#ifndef HOMEPLUS_SVC_JS_H
#define HOMEPLUS_SVC_JS_H

#include <stddef.h>
#include <stdint.h>

#include "cJSON.h"

cJSON *js_parse(const char *s, size_t len);             /* JSON.parse(): NULL if there's more behind it than white space. s[len] is '\0' */
const cJSON *js_get(const cJSON *obj, const char *key); /* obj.key; NULL when there's none */
const char *js_str(const cJSON *obj, const char *key);  /* obj.key where it's a string, else "" */
int js_yes(const cJSON *v);                             /* what `if (v)` makes of it: not null, false, 0 or "" */
double js_number(const cJSON *v);                       /* Number(v), NAN where JavaScript gives NaN */
double js_number_or_0(const cJSON *v);                  /* Number(v) || 0 */
int64_t js_int(const cJSON *obj, const char *key);      /* obj.key where it's a number, whole, else 0 */
/* A number without its fraction: 0 for NAN, and the nearest there is for one too big (C leaves those casts open). An
 * int64_t stops at 2^53, as far as JavaScript's are exact: two can be added, and s made ms, without a look. */
int64_t js_to_int64(double n);
int js_to_int(double n);
void js_set(cJSON *obj, const char *key, cJSON *value); /* obj.key = value, in its place if it was there; takes value */

/* White space as trim() and \s have it: more than ASCII's (a no-break space, an ideographic one) */
size_t js_space(const char *s);                         /* the bytes of one at the start of s, or 0 */
size_t js_trim_end(const char *s, size_t len);          /* the length of s[0..len) without those at its end */
void js_trim(char *s);                                  /* s = s.trim() */
char *js_trimmed(const char *s);                        /* s.trim(), "" of NULL; the caller frees it */

/* Both count as JavaScript does, in UTF-16 units: a letter is one, an emoji two */
size_t js_length(const char *s);
char *js_first(const char *s, size_t units);            /* s.slice(0, units), but never half a letter; the caller frees it */

#endif /* HOMEPLUS_SVC_JS_H */

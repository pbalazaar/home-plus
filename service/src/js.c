/* JSON values and texts read as JavaScript read them. See js.h. */
#include "js.h"

#include <limits.h>
#include <math.h>
#include <stdlib.h>
#include <string.h>

cJSON *js_parse(const char *s, size_t len)
{
    return s && len ? cJSON_ParseWithLengthOpts(s, len + 1, NULL, 1) : NULL;
}

const cJSON *js_get(const cJSON *obj, const char *key)
{
    return cJSON_IsObject(obj) ? cJSON_GetObjectItemCaseSensitive(obj, key) : NULL;
}

const char *js_str(const cJSON *obj, const char *key)
{
    const char *s = cJSON_GetStringValue(js_get(obj, key));
    return s ? s : "";
}

int js_yes(const cJSON *v)
{
    if (!v || cJSON_IsNull(v) || cJSON_IsFalse(v) || cJSON_IsInvalid(v)) return 0;
    if (cJSON_IsNumber(v)) return v->valuedouble != 0 && v->valuedouble == v->valuedouble;
    if (cJSON_IsString(v)) return v->valuestring && v->valuestring[0];
    return 1;
}

double js_number(const cJSON *v)
{
    if (cJSON_IsNumber(v)) return v->valuedouble;
    if (cJSON_IsNull(v) || cJSON_IsFalse(v)) return 0;
    if (cJSON_IsTrue(v)) return 1;
    if (!cJSON_IsString(v)) return NAN;
    const char *s = v->valuestring;
    size_t w, len;
    while ((w = js_space(s)) != 0) s += w;
    len = js_trim_end(s, strlen(s));
    if (!len) return 0;
    if (strspn(s, "+-.0123456789eE") < len) return NAN;
    char *end;
    double n = strtod(s, &end);
    return end == s + len ? n : NAN;
}

double js_number_or_0(const cJSON *v)
{
    double n = js_number(v);
    return isnan(n) ? 0 : n;
}

int64_t js_to_int64(double n)
{
    static const double farthest = 9007199254740992.0;
    return isnan(n) ? 0 : (int64_t)fmax(-farthest, fmin(n, farthest));
}

int js_to_int(double n)
{
    return isnan(n) ? 0 : (int)fmax(INT_MIN, fmin(n, INT_MAX));
}

int64_t js_int(const cJSON *obj, const char *key)
{
    const cJSON *v = js_get(obj, key);
    return cJSON_IsNumber(v) ? js_to_int64(v->valuedouble) : 0;
}

void js_set(cJSON *obj, const char *key, cJSON *value)
{
    if (!value) return;
    if (!cJSON_GetObjectItemCaseSensitive(obj, key)) cJSON_AddItemToObject(obj, key, value);
    else cJSON_ReplaceItemInObjectCaseSensitive(obj, key, value);
}

size_t js_space(const char *s)
{
    const unsigned char *p = (const unsigned char *)s;
    if (p[0] == ' ' || (p[0] >= '\t' && p[0] <= '\r')) return 1;
    if (p[0] == 0xC2) return p[1] == 0xA0 ? 2 : 0;
    if (p[0] == 0xE1) return p[1] == 0x9A && p[2] == 0x80 ? 3 : 0;
    if (p[0] == 0xE2 && p[1] == 0x80)
        return (p[2] >= 0x80 && p[2] <= 0x8A) || p[2] == 0xA8 || p[2] == 0xA9 || p[2] == 0xAF ? 3 : 0;
    if (p[0] == 0xE2) return p[1] == 0x81 && p[2] == 0x9F ? 3 : 0;
    if (p[0] == 0xE3) return p[1] == 0x80 && p[2] == 0x80 ? 3 : 0;
    if (p[0] == 0xEF) return p[1] == 0xBB && p[2] == 0xBF ? 3 : 0;
    return 0;
}

size_t js_trim_end(const char *s, size_t len)
{
    for (;;) {
        size_t w = 1;
        while (w <= 3 && w <= len && js_space(s + len - w) != w) w++;
        if (w > 3 || w > len) return len;
        len -= w;
    }
}

void js_trim(char *s)
{
    size_t start = 0, w;
    while ((w = js_space(s + start)) != 0) start += w;
    size_t len = js_trim_end(s + start, strlen(s + start));
    memmove(s, s + start, len);
    s[len] = '\0';
}

char *js_trimmed(const char *s)
{
    char *out = strdup(s ? s : "");
    if (out) js_trim(out);
    return out;
}

/* The bytes of s its first `max` units take, and how many units those are */
static size_t measure(const char *s, size_t max, size_t *units)
{
    size_t i = 0, n = 0;
    while (s && s[i]) {
        unsigned char c = (unsigned char)s[i];
        size_t len = c < 0xC0 ? 1 : c < 0xE0 ? 2 : c < 0xF0 ? 3 : 4, wide = len == 4 ? 2 : 1;
        if (n + wide > max) break;
        size_t k = 1;
        while (k < len && ((unsigned char)s[i + k] & 0xC0) == 0x80) k++;
        i += k;
        n += wide;
    }
    if (units) *units = n;
    return i;
}

size_t js_length(const char *s)
{
    size_t n;
    measure(s, (size_t)-1, &n);
    return n;
}

char *js_first(const char *s, size_t units)
{
    size_t len = measure(s, units, NULL);
    char *out = malloc(len + 1);
    if (!out) return NULL;
    if (len) memcpy(out, s, len);
    out[len] = '\0';
    return out;
}

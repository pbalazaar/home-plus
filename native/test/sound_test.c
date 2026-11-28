/* Focus sounds: the launcher's synth makes the Control Center's sounds (tools/make-sounds.py's WAVs, the
 * directory given), the small tick is sound, and the stereo mix pans and clips as sound.h says. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include "sound.h"

static int failures;
static void check(int good, const char *what)
{
    if (!good) { printf("  FAIL: %s\n", what); failures++; }
}

static unsigned le(const unsigned char *b, int n)
{
    unsigned v = 0;
    while (n--) v = v << 8 | b[n];
    return v;
}

/* the samples of a 16-bit mono 48 kHz WAV as make-sounds.py writes it (n of them), NULL if it isn't one */
static int16_t *wav(const char *dir, const char *name, int *n)
{
    char path[512];
    snprintf(path, sizeof path, "%s/%s", dir, name);
    FILE *f = fopen(path, "rb");
    if (!f) return NULL;
    unsigned char h[44], *b = NULL;
    int16_t *s = NULL;
    if (fread(h, 1, sizeof h, f) == sizeof h && !memcmp(h, "RIFF", 4) && !memcmp(h + 8, "WAVEfmt ", 8) &&
        le(h + 20, 2) == 1 && le(h + 22, 2) == 1 && le(h + 24, 4) == 48000 && le(h + 34, 2) == 16 &&
        !memcmp(h + 36, "data", 4)) {
        *n = (int)(le(h + 40, 4) / 2);
        b = malloc((size_t)*n * 2 + 1);
        s = malloc((size_t)*n * sizeof *s + 1);
        if (b && s && fread(b, 2, (size_t)*n, f) == (size_t)*n)
            for (int i = 0; i < *n; i++) s[i] = (int16_t)le(b + 2 * i, 2);
        else free(s), s = NULL;
    }
    free(b);
    fclose(f);
    return s;
}

static int16_t *render(int which, int *n)
{
    *n = snd_render(which, NULL);
    int16_t *s = malloc((size_t)*n * sizeof *s + 1);
    if (s && snd_render(which, s) != *n) free(s), s = NULL;
    return s;
}

static void same(const char *dir, int which, const char *name)
{
    char what[128];
    int n, m;
    int16_t *a = render(which, &n), *b = wav(dir, name, &m);
    snprintf(what, sizeof what, "%s is there, a 16-bit mono 48 kHz WAV", name);
    check(b != NULL, what);
    if (a && b) {
        snprintf(what, sizeof what, "sound.c makes %s: as long (%d, %d samples)", name, n, m);
        check(n == m, what);
        int worst = 0;
        for (int i = 0; i < n && i < m; i++) worst = abs(a[i] - b[i]) > worst ? abs(a[i] - b[i]) : worst;
        snprintf(what, sizeof what, "sound.c makes %s: within 1 of every sample (worst %d)", name, worst);
        check(worst <= 1, what);
    }
    free(a);
    free(b);
}

int main(int argc, char **argv)
{
    const char *dir = argc > 1 ? argv[1] : "qml/sounds";
    same(dir, SND_TICK, "tick.wav");
    same(dir, SND_TICK_LARGE, "tick-large.wav");
    same(dir, SND_SELECT, "select.wav");

    /* the clock's tick has no WAV (the Control Center has nothing that small) */
    int n, peak = 0;
    int16_t *s = render(SND_TICK_SMALL, &n);
    check(s && n == 1632, "the small tick is 34 ms");
    for (int i = 0; s && i < n; i++) peak = abs(s[i]) > peak ? abs(s[i]) : peak;
    check(peak > 3000 && peak < 8000, "the small tick is about as loud as the medium one");
    check(s && s[0] == 0 && s[n - 1] == 0, "the small tick starts and ends in silence");
    free(s);
    check(snd_render(SND_COUNT, NULL) == 0 && snd_render(-1, NULL) == 0, "there are only SND_COUNT sounds");

    /* the stereo mix */
    int16_t in[3] = { 10000, -32768, 32767 }, q[6] = { 0 };
    snd_mix(q, in, 3, 1, 0.5f);
    check(q[0] == 10000 && q[1] == 10000 && q[2] == -32768 && q[3] == -32768 && q[4] == 32767 && q[5] == 32767,
          "in the middle, both sides get the sound as it is");
    int16_t left[2] = { 0 }, right[2] = { 0 }, far[2] = { 0 };
    snd_mix(left, in, 1, 1, 0);
    snd_mix(right, in, 1, 1, 1);
    snd_mix(far, in, 1, 1, -3);
    double l = left[0] / 10000.0, r = left[1] / 10000.0;
    check(left[0] > left[1] && left[1] > 0, "at the left edge it leans left, and the right still hears it");
    check(fabs(l * l + r * r - 2) < 0.001, "the pan keeps the power");
    check(right[0] == left[1] && right[1] == left[0], "the right edge is the left mirrored");
    check(far[0] == left[0] && far[1] == left[1], "past the edge is the edge");
    int16_t half[2] = { 0 };
    snd_mix(half, in, 1, 0.5f, 0.5f);
    check(half[0] == 5000 && half[1] == 5000, "the gain scales it");
    int16_t loud[2] = { 30000, -30000 }, hit[1] = { 10000 }, neg[1] = { -10000 }, quiet[2] = { -30000, 30000 };
    snd_mix(loud, hit, 1, 1, 0.5f);
    snd_mix(quiet, neg, 1, 1, 0.5f);
    check(loud[0] == 32767 && loud[1] == -20000, "it adds to what's there, clipping at full scale");
    check(quiet[0] == -32768 && quiet[1] == 20000, "...below as well as above");

    printf(failures ? "sound: %d failed\n" : "sound: all passed\n", failures);
    return failures != 0;
}

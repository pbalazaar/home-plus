/* Focus sounds: the launcher's synth makes the Control Center's sounds (tools/make-sounds.py's WAVs, the
 * directory given), the small tick is sound, the stereo mix pans and clips as sound.h says, webOS 4's SDL is told which
 * driver to use, and the audio device (SDL's, stood in) gets each sound whole, added to what it hasn't played yet. */
#include <math.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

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

/* The audio device: it takes its next frames when the test says so, and AROUND of them just before it's locked and as
 * soon as it's let go, as SDL's thread may. */
#define AROUND 256
static struct {
    SDL_AudioSpec spec;
    int opened, closed, paused, locked, refuse;
    int16_t heard[2 * 48000]; /* what it has taken: n frames */
    int n;
} dev;
static Uint32 now_ms = 1000;

static void take_bytes(int len)
{
    Uint8 *to = (Uint8 *)(dev.heard + 2 * dev.n);
    int asks = !dev.paused && dev.spec.callback;
    memset(to, asks ? 0x55 : 0, (size_t)len); /* (SDL leaves clearing it to the callback) */
    if (asks) dev.spec.callback(dev.spec.userdata, to, len);
    dev.n += len / 4;
}
static void take(int frames) { take_bytes(4 * frames); }

/* SDL itself: 2.0.<patch>, which reads SDL_AUDIODRIVER as its sound starts, and only then */
static struct { int patch, refuse; char asked[16], driver[16]; } sdl;
void SDL_GetVersion(SDL_version *v)
{
    v->major = 2;
    v->minor = 0;
    v->patch = (Uint8)sdl.patch;
}
int SDL_setenv(const char *name, const char *value, int overwrite)
{
    if (!strcmp(name, "SDL_AUDIODRIVER")) snprintf(sdl.asked, sizeof sdl.asked, "%s", value);
    return 0;
}
int SDL_InitSubSystem(Uint32 flags)
{
    memcpy(sdl.driver, sdl.asked, sizeof sdl.driver);
    return sdl.refuse ? -1 : 0;
}
Uint32 SDL_GetTicks(void) { return now_ms; }
SDL_AudioDeviceID SDL_OpenAudioDevice(const char *name, int capture, const SDL_AudioSpec *want, SDL_AudioSpec *have,
                                      int changes)
{
    if (dev.refuse) return 0;
    dev.spec = *want;
    dev.paused = 1;
    dev.opened++;
    return 2;
}
void SDL_PauseAudioDevice(SDL_AudioDeviceID id, int pause_on) { dev.paused = pause_on; }
void SDL_LockAudioDevice(SDL_AudioDeviceID id)
{
    take(AROUND);
    dev.locked++;
}
void SDL_UnlockAudioDevice(SDL_AudioDeviceID id)
{
    dev.locked--;
    take(AROUND);
}
void SDL_CloseAudioDevice(SDL_AudioDeviceID id) { dev.closed++; }

/* the device has heard just these sounds, each whole, from the frame it was played at */
typedef struct { int which, at; float x; } Played;
static int heard(const Played *p, int np)
{
    int16_t *want = calloc((size_t)dev.n * 2 + 2, sizeof *want);
    int good = want != NULL;
    for (int i = 0; good && i < np; i++) {
        int n;
        int16_t *s = render(p[i].which, &n);
        good = s && p[i].at + n <= dev.n;
        if (good) snd_mix(want + 2 * p[i].at, s, n, 1, p[i].x);
        free(s);
    }
    good = good && !memcmp(want, dev.heard, (size_t)dev.n * 4);
    free(want);
    return good;
}

static void device(void)
{
    sdl.patch = 5; /* webOS 4's */
    sdl.refuse = 1;
    snd_driver();
    snd_init();
    check(!strcmp(sdl.driver, "pulseaudio"), "webOS 4's SDL uses PulseAudio (LG's own driver crashes there)");
    snd_play(SND_SELECT, 0.5f);
    check(!snd_active() && !dev.opened, "without PulseAudio there are no sounds, and no device is opened");
    sdl.patch = 10; /* webOS 5's */
    sdl.refuse = 0;
    sdl.asked[0] = 0;
    snd_driver();
    snd_init();
    check(!sdl.driver[0], "a later SDL picks its own driver");
    check(!snd_active() && !dev.opened, "no device before the first sound");
    snd_enable(0);
    snd_play(SND_SELECT, 0.5f);
    check(!dev.opened, "none with the sounds off");
    snd_enable(1);
    dev.refuse = 1;
    snd_play(SND_SELECT, 0.5f);
    check(!snd_active(), "a device that can't be opened isn't one");
    dev.refuse = 0;

    snd_play(SND_SELECT, 0.25f);
    check(snd_active() && dev.opened == 1 && !dev.paused, "the first sound opens it, and it plays");
    check(dev.spec.freq == 48000 && dev.spec.format == AUDIO_S16SYS && dev.spec.channels == 2, "16-bit stereo at 48 kHz");
    check(dev.spec.callback != NULL,
          "it's opened with a callback (without one, webOS 4's SDL 2.0.5 sets aside 67 MB for SDL's own queue)");
    if (!dev.spec.callback) return;

    take(512);
    now_ms += 400; /* (ticks any closer are softer) */
    int tick = dev.n + AROUND;
    snd_play(SND_TICK, 0.75f);
    check(!dev.locked, "it's let go again");
    take_bytes(2229); /* 557 frames and a byte: what SDL 2.0.5 asks for when it converts to 44.1 kHz */
    take(9600);
    check(heard((Played[]){ { SND_SELECT, AROUND, 0.25f }, { SND_TICK, tick, 0.75f } }, 2),
          "a tick is added to the rest of the OK before it, and silence follows");

    int later = dev.n + AROUND;
    snd_play(SND_SELECT, 1);
    take(9600);
    check(heard((Played[]){ { SND_SELECT, AROUND, 0.25f }, { SND_TICK, tick, 0.75f }, { SND_SELECT, later, 1 } }, 3),
          "a sound after the silence starts at once, on its own");

    now_ms += 30000;
    snd_idle();
    check(snd_active() && !dev.closed, "it stays open for 30 quiet seconds");
    now_ms++;
    snd_idle();
    check(!snd_active() && dev.closed == 1, "then it's closed");

    snd_play(SND_SELECT, 0.5f);
    snd_suspend(); /* another app is in front */
    check(!snd_active() && dev.closed == 2, "it's closed at once for another app");
    dev.n = 0;
    snd_play(SND_TICK_LARGE, 0.5f);
    take(9600);
    check(dev.opened == 3 && heard((Played[]){ { SND_TICK_LARGE, AROUND, 0.5f } }, 1),
          "opened again, it plays the new sound, and nothing of the one cut off");
    snd_suspend();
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

    device();

    printf(failures ? "sound: %d failed\n" : "sound: all passed\n", failures);
    return failures != 0;
}

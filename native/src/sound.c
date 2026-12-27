/* Home+ native: focus sounds. See sound.h. */
#include "sound.h"

#include <math.h>
#include <stdlib.h>
#include <string.h>

#include <SDL.h>

#define RATE 48000
#define FRAME 4        /* bytes: 16 bits for each side */
#define QUIET_MS 30000 /* a soundbar may clip the first sound after reopening */
#define TICK_GAP 60    /* held arrows: one tick per 60 ms at most */

/* A sound is one or two layers struck together, each its own voice on a note
 * of its own (ratio times the sound's). A voice is a few partials (ratio to
 * its note, level, decay ms) gliding together from (1 + glide) times the note
 * into it over glide_ms, a short attack, and a little low-passed contact noise
 * (click: its level, decay ms and cut-off Hz). Each hit strikes every layer,
 * at its own time (ms), level and pitch. The same numbers, and the same maths,
 * as tools/make-sounds.py; the design doc says how they were chosen. */
typedef struct { double ratio, level, decay; } Partial;
typedef struct {
    double ratio, glide, glide_ms, attack_ms, click, click_ms, click_hz;
    int np;
    Partial p[3];
} Layer;
typedef struct { double at, gain, pitch; } Hit;
typedef struct {
    double f, ms, fade_ms; /* the note (Hz), the length, the fade to silence at its end */
    int nhits;
    Hit hit[2];
    Layer layer[2]; /* the click, the knock */
} Voice;

/* Key: a click on B5 with overtones off the harmonics, as wood's are, on a soft E4 knock */
static const Voice TICK = {
    329.63, 34, 10, 1, { { 0, 1, 1 } },
    { { 3, 0.12, 1.2, 0.2, 0.4, 1, 3200, 3, { { 1, 1, 5.5 }, { 2.32, 0.5, 2.8 }, { 4.6, 0.2, 1.4 } } },
      { 1, 0.5, 2, 0.3, 0, 0, 0, 2, { { 1, 1, 8 }, { 2, 0.35, 4 } } } },
};
/* OK: a B4 click on a B3 knock, then a smaller one a fifth up: the bounce */
static const Voice SELECT = {
    246.94, 120, 30, 2, { { 0, 1, 1 }, { 55, 0.35, 1.5 } },
    { { 2, 0.2, 2, 0.3, 0.3, 1.4, 3000, 3, { { 1, 1, 16 }, { 2.32, 0.3, 6 }, { 4.6, 0.1, 2.5 } } },
      { 1, 0.6, 3, 0.3, 0.15, 1.6, 1800, 3, { { 1, 1, 22 }, { 2, 0.45, 9 }, { 3, 0.15, 4 } } } },
};

/* Each sound: its voice, moved (semitones) and its ring scaled for the size of
 * what has focus, as tvOS does (deeper and longer on a big item), and each
 * layer's level. The levels are baked: each layer brought to the same loudness,
 * mixed 40% of the way to the knock (equal power), then the whole as loud as
 * the old sounds were, by BS.1770's K-weighted energy over 200 ms. */
static const struct { const Voice *v; double semis, ring, gain[2]; } SOUND[SND_COUNT] = {
    [SND_TICK] = { &TICK, 0, 1, { 0.1083908, 0.07516145 } },
    [SND_TICK_SMALL] = { &TICK, 5, 0.85, { 0.10815, 0.08177298 } },
    [SND_TICK_LARGE] = { &TICK, -5, 1.15, { 0.1056471, 0.07008958 } },
    [SND_SELECT] = { &SELECT, 0, 1, { 0.1376179, 0.1019682 } },
};

static struct {
    SDL_AudioDeviceID dev;
    Sint16 *buf[SND_COUNT];
    int len[SND_COUNT];
    Sint16 *q; /* what the device plays, as stereo frames: qlen of them, qat taken so far */
    int qlen, qat;
    int tried, ready, on;
    float opening; /* ms the device took to open, till snd_open_ms() has said it */
    Uint32 last;
} A = { .on = 1 };

/* One hit on one layer, added into out */
static void strike(double *out, int n, const Layer *L, double f, double ring, const Hit *h)
{
    int start = (int)floor(h->at * RATE / 1000 + 0.5);
    double ph[3] = { 0 }, lp = 0, lpa = 1 - exp(-2 * M_PI * L->click_hz / RATE);
    Uint32 seed = 2463534242u;
    for (int i = start; i < n; i++) {
        double t = (double)(i - start) / RATE, ms = t * 1000;
        double p = 1 + L->glide * exp(-ms / L->glide_ms);
        double att = ms < L->attack_ms ? pow(sin(M_PI / 2 * ms / L->attack_ms), 2) : 1;
        double v = 0;
        for (int k = 0; k < L->np; k++) {
            ph[k] += 2 * M_PI * f * L->p[k].ratio * p / RATE;
            v += L->p[k].level * exp(-ms / (L->p[k].decay * ring)) * sin(ph[k]);
        }
        if (L->click != 0) {
            seed ^= seed << 13;
            seed ^= seed >> 17;
            seed ^= seed << 5;
            double nz = (double)(seed & 0xffff) / 32768 - 1;
            lp += (nz - lp) * lpa;
            v += L->click * lp * exp(-ms / L->click_ms);
        }
        out[i] += h->gain * att * v;
    }
}

/* A layer: every hit, then the fade to silence, so a sound cut short doesn't click */
static void layer(double *x, int n, const Voice *v, const Layer *L, double semis, double ring)
{
    double f = v->f * L->ratio * pow(2, semis / 12);
    for (int h = 0; h < v->nhits; h++) strike(x, n, L, f * v->hit[h].pitch, ring, &v->hit[h]);
    int nf = (int)floor(RATE * v->fade_ms / 1000 + 0.5);
    for (int i = n - nf; i < n; i++) x[i] *= pow(cos(M_PI / 2 * (i - (n - nf)) / nf), 2);
}

int snd_render(int which, int16_t *out)
{
    if (which < 0 || which >= SND_COUNT) return 0;
    const Voice *v = SOUND[which].v;
    double ring = SOUND[which].ring, ms = v->ms * (ring > 1 ? fmin(ring, 1.6) : 1); /* a longer ring, a longer sound */
    int n = (int)floor(RATE * ms / 1000 + 0.5);
    if (!out) return n;
    double *x = malloc((size_t)n * sizeof *x), *y = calloc((size_t)n, sizeof *y);
    if (!x || !y) {
        free(x);
        free(y);
        return 0;
    }
    for (int k = 0; k < 2; k++) {
        memset(x, 0, (size_t)n * sizeof *x);
        layer(x, n, v, &v->layer[k], SOUND[which].semis, ring);
        for (int i = 0; i < n; i++) y[i] += x[i] * SOUND[which].gain[k];
    }
    for (int i = 0; i < n; i++) out[i] = (int16_t)floor(fmax(-1, fmin(1, y[i])) * 32767 + 0.5);
    free(x);
    free(y);
    return n;
}

/* Panned by where it happens: from -0.6 at the screen's left edge to 0.6 at its
 * right, so a sound at an edge leans that way without leaving the other side.
 * Equal power, as loud on each side in the middle as the mono sound was. */
void snd_mix(int16_t *q, const int16_t *s, int n, float g, float x)
{
    double pan = (fmin(1, fmax(0, x)) - 0.5) * 2 * 0.6, a = (pan + 1) * M_PI / 4;
    double side[2] = { g * M_SQRT2 * cos(a), g * M_SQRT2 * sin(a) };
    for (int i = 0; i < n; i++)
        for (int c = 0; c < 2; c++) {
            long v = q[2 * i + c] + lrint(s[i] * side[c]);
            q[2 * i + c] = (int16_t)(v < -32768 ? -32768 : v > 32767 ? 32767 : v);
        }
}

/* tvOS plays quick moves softer: as loud as ever when they come 350 ms or more
 * apart, 7 dB down at 90 ms or less, and in between, a straight line in dB */
static float softer(Uint32 dt)
{
    if (dt >= 350) return 1;
    return (float)pow(10, -7 * fmin(1, (350 - dt) / 260.0) / 20);
}

/* webOS 4's SDL, 2.0.5, picks LG's own driver by itself, which crashed on a UM7400PLB as the first sound opened
 * the device (in LG's libkadaptor: issue 136). PulseAudio plays on that model; where it can't be reached, there are
 * no sounds. webOS 5 has 2.0.10. */
void snd_driver(void)
{
    SDL_version sdl;
    SDL_GetVersion(&sdl);
    if (SDL_VERSIONNUM(sdl.major, sdl.minor, sdl.patch) < SDL_VERSIONNUM(2, 0, 10))
        SDL_setenv("SDL_AUDIODRIVER", "pulseaudio", 0);
}

void snd_init(void)
{
    A.tried = 1;
    if (SDL_InitSubSystem(SDL_INIT_AUDIO) != 0) return;
    int most = 0;
    for (int i = 0; i < SND_COUNT; i++) {
        A.buf[i] = malloc((size_t)snd_render(i, NULL) * sizeof *A.buf[i]);
        if (!A.buf[i]) return;
        A.len[i] = snd_render(i, A.buf[i]);
        if (A.len[i] > most) most = A.len[i];
    }
    A.q = malloc((size_t)most * 2 * sizeof *A.q);
    if (!A.q) return;
    A.ready = 1;
}

int snd_warm(void)
{
    if (A.tried || !A.on) return 0;
    snd_init();
    return 1;
}

float snd_open_ms(void)
{
    float ms = A.opening;
    A.opening = 0;
    return ms;
}

void snd_enable(int on) { A.on = on; }

/* The device's next len bytes: what it hasn't taken of A.q yet, then silence. SDL calls this on the device's own
 * thread, with the device locked.
 * It's here because SDL's own queue (SDL_QueueAudio) won't do on webOS 4: for a device opened without a callback, the
 * SDL there, 2.0.5, sets aside 67 MB (8,192 packets of 8 KB where one was meant; 2.0.6 fixed it). Keep it light: with
 * a callback, that SDL gives the thread only 64 KB of stack. */
static void SDLCALL feed(void *user, Uint8 *out, int len)
{
    int n = len / FRAME, left = A.qlen - A.qat;
    if (n > left) n = left;
    memcpy(out, A.q + 2 * A.qat, (size_t)n * FRAME);
    memset(out + n * FRAME, 0, (size_t)(len - n * FRAME));
    A.qat += n;
}

void snd_play(int which, float x)
{
    if (!A.tried && A.on) snd_init(); /* (there has been no quiet moment yet) */
    if (!A.ready || !A.on || which < 0 || which >= SND_COUNT || !A.len[which]) return;
    Uint32 now = SDL_GetTicks();
    float g = 1;
    if (which != SND_SELECT) {
        static Uint32 last_move, last_tick;
        Uint32 dt = now - last_move; /* the moves themselves, the ones too quick to tick too */
        last_move = now;
        if (now - last_tick < TICK_GAP) return;
        last_tick = now;
        g = softer(dt);
    }
    if (!A.dev) {
        SDL_AudioSpec want = { 0 }, have;
        want.freq = RATE;
        want.format = AUDIO_S16SYS;
        want.channels = 2;
        want.samples = 512;
        want.callback = feed;
        Uint64 t0 = SDL_GetPerformanceCounter();
        A.dev = SDL_OpenAudioDevice(NULL, 0, &want, &have, 0);
        A.opening = (float)((SDL_GetPerformanceCounter() - t0) * 1000.0 / SDL_GetPerformanceFrequency());
        if (!A.dev) return;
        SDL_PauseAudioDevice(A.dev, 0);
    }
    /* Mixed into what is still to be heard, so a tick doesn't cut an OK short:
     * the device takes from the front, and takes nothing while it's locked. */
    SDL_LockAudioDevice(A.dev);
    int left = A.qlen - A.qat, n = A.len[which] > left ? A.len[which] : left;
    memmove(A.q, A.q + 2 * A.qat, (size_t)left * FRAME);
    memset(A.q + 2 * left, 0, (size_t)(n - left) * FRAME);
    snd_mix(A.q, A.buf[which], A.len[which], g, x);
    A.qlen = n;
    A.qat = 0;
    SDL_UnlockAudioDevice(A.dev);
    A.last = now;
}

void snd_idle(void)
{
    if (A.dev && SDL_GetTicks() - A.last > QUIET_MS) snd_suspend();
}

void snd_suspend(void)
{
    if (!A.dev) return;
    SDL_CloseAudioDevice(A.dev);
    A.dev = 0;
    A.qlen = A.qat = 0;
}

int snd_active(void) { return A.dev != 0; }

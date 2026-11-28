/* Home+ native: focus sounds, synthesised at start-up (no Apple audio): Key, a
 * crisp click on a soft knock when focus moves, and a fuller one with a small
 * bounce on select. As tvOS plays its focus sound, the tick is deeper on a big
 * item and higher on a small one, softer when moves come quickly, and every
 * sound follows the focus left and right (stereo). Design:
 * docs/plans/2026-11-28-focus-sounds-design.md. The audio device is opened on
 * the first sound and closed again after a few quiet seconds, so an idle Home+
 * costs no CPU and other apps get the audio to themselves. */
#ifndef HOMEPLUS_SOUND_H
#define HOMEPLUS_SOUND_H

#include <stdint.h>

/* the tick on a medium item (an app tile), on a small one (the top bar's
 * button) and on a big one (the Top Shelf, the App Switcher's cards); select */
enum { SND_TICK, SND_TICK_SMALL, SND_TICK_LARGE, SND_SELECT, SND_COUNT };

void snd_init(void);
void snd_enable(int on);
/* x: where on the screen it happens, from 0 (left) to 1 (right) */
void snd_play(int which, float x);
/* Call regularly: closes the device once it has been quiet for a while. */
void snd_idle(void);
/* Another app is in front: release the device now. */
void snd_suspend(void);
/* 1 while the audio device is open (the loop wakes to close it). */
int snd_active(void);

/* For the tests. The sound as 16-bit mono, the same samples as
 * tools/make-sounds.py's WAVs: returns how many (out NULL: only counts them). */
int snd_render(int which, int16_t *out);
/* Adds n mono samples s at gain g into the stereo frames q, panned to x as
 * snd_play does, clipping at full scale. */
void snd_mix(int16_t *q, const int16_t *s, int n, float g, float x);

#endif

#!/usr/bin/env python3
"""Writes native/qml/sounds/tick.wav, tick-large.wav and select.wav: Home+'s focus sounds, Key (native/src/sound.c:
the same numbers and the same maths, so its tests can compare them), for the Control Center over other apps,
which LG's compositor plays. It has no small items, so no small tick.
python3 tools/make-sounds.py
"""
import math
import os
import struct
import wave

RATE = 48000
ROOT = os.path.join(os.path.dirname(os.path.abspath(__file__)), '..')

# As sound.c's Voice: the note (Hz), length and fade (ms), the hits (at ms, gain, pitch) and the layers, the click
# then the knock: (ratio, glide, glide ms, attack ms, click, click ms, click Hz, partials (ratio, level, decay ms))
TICK = dict(f=329.63, ms=34, fade_ms=10, hits=[(0, 1, 1)], layers=[
    (3, 0.12, 1.2, 0.2, 0.4, 1, 3200, [(1, 1, 5.5), (2.32, 0.5, 2.8), (4.6, 0.2, 1.4)]),
    (1, 0.5, 2, 0.3, 0, 0, 0, [(1, 1, 8), (2, 0.35, 4)]),
])
SELECT = dict(f=246.94, ms=120, fade_ms=30, hits=[(0, 1, 1), (55, 0.35, 1.5)], layers=[
    (2, 0.2, 2, 0.3, 0.3, 1.4, 3000, [(1, 1, 16), (2.32, 0.3, 6), (4.6, 0.1, 2.5)]),
    (1, 0.6, 3, 0.3, 0.15, 1.6, 1800, [(1, 1, 22), (2, 0.45, 9), (3, 0.15, 4)]),
])
# As sound.c's SOUND: the voice, semitones, ring and each layer's (baked) level
SOUNDS = {
    'tick.wav': (TICK, 0, 1, (0.1083908, 0.07516145)),
    'tick-large.wav': (TICK, -5, 1.15, (0.1056471, 0.07008958)),
    'select.wav': (SELECT, 0, 1, (0.1376179, 0.1019682)),
}


def strike(out, layer, f, ring, hit):
    """One hit on one layer, added into out."""
    _, glide, glide_ms, attack_ms, click, click_ms, click_hz, partials = layer
    start = math.floor(hit[0] * RATE / 1000 + 0.5)
    ph, lp, lpa, seed = [0.0] * len(partials), 0.0, 1 - math.exp(-2 * math.pi * click_hz / RATE), 2463534242
    for i in range(start, len(out)):
        t = (i - start) / RATE
        ms = t * 1000
        p = 1 + glide * math.exp(-ms / glide_ms)
        att = math.sin(math.pi / 2 * ms / attack_ms) ** 2 if ms < attack_ms else 1
        v = 0.0
        for k, (ratio, level, decay) in enumerate(partials):
            ph[k] += 2 * math.pi * f * ratio * p / RATE
            v += level * math.exp(-ms / (decay * ring)) * math.sin(ph[k])
        if click:
            seed ^= (seed << 13) & 0xffffffff
            seed ^= seed >> 17
            seed ^= (seed << 5) & 0xffffffff
            nz = (seed & 0xffff) / 32768 - 1
            lp += (nz - lp) * lpa
            v += click * lp * math.exp(-ms / click_ms)
        out[i] += hit[1] * att * v


def render(voice, semis, ring, gains):
    """The sound as 16-bit samples: each layer, its hits and its fade to silence, at its level."""
    ms = voice['ms'] * (min(ring, 1.6) if ring > 1 else 1)
    n = math.floor(RATE * ms / 1000 + 0.5)
    nf = math.floor(RATE * voice['fade_ms'] / 1000 + 0.5)
    y = [0.0] * n
    for layer, gain in zip(voice['layers'], gains):
        x, f = [0.0] * n, voice['f'] * layer[0] * 2 ** (semis / 12)
        for hit in voice['hits']:
            strike(x, layer, f * hit[2], ring, hit)
        for i in range(n - nf, n):
            x[i] *= math.cos(math.pi / 2 * (i - (n - nf)) / nf) ** 2
        for i in range(n):
            y[i] += x[i] * gain
    return [math.floor(max(-1.0, min(1.0, v)) * 32767 + 0.5) for v in y]


def write(name, samples):
    path = os.path.join(ROOT, 'native/qml/sounds', name)
    os.makedirs(os.path.dirname(path), exist_ok=True)
    with wave.open(path, 'wb') as w:
        w.setnchannels(1)
        w.setsampwidth(2)
        w.setframerate(RATE)
        w.writeframes(struct.pack('<%dh' % len(samples), *samples))
    print('wrote', os.path.relpath(path, ROOT))


for name, (voice, semis, ring, gains) in SOUNDS.items():
    write(name, render(voice, semis, ring, gains))

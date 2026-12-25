# Focus sounds: Key

Home+ ticked when focus moved and chimed on OK: a bright two-tone ping (2.6 kHz, 30 ms) and a higher
note (880 Hz, 90 ms). The owner wanted something lower and bouncier that feels more premium. The new
sounds are called Key, and they're played the way tvOS plays its focus sound.

## What the owner chose

The owner listened to the candidates on a listening page: a mock Home+ screen driven by the arrow keys,
playing each set through the same synth as the TV.

1. Five sets: Pebble, Felt, Bubble, Thock and Spring.
2. Mixes of the two favourites, Pebble and Thock, which the owner fine-tuned.
3. The owner asked for the Apple TV's own sounds. Those are Apple's and can't ship, so the choice was
   original sounds played the tvOS way, compared by ear with an Apple TV. That round had the tuned
   Pebble + Thock and a new, shorter set, Key, each with three tvOS behaviours that could be switched
   on and off.

The owner picked Key as designed, with all three behaviours on.

## The sound

| | Tick | OK |
|---|---|---|
| Click | B5, overtones at 2.32× and 4.6× (off the harmonics, as wood's are), with a short contact noise | B4, the same overtones and contact |
| Knock | E4 with its octave | B3 with two harmonics and a softer contact |
| Mix | 40% of the way from the click to the knock | the same |
| Shape | 34 ms, the pitch dropping into the note as it lands | 120 ms, then a smaller hit a fifth up 55 ms later (the bounce) |

Every sound ends in a fade to silence, so one cut short doesn't click.

The levels match the old sounds by their K-weighted energy over 200 ms (ITU-R BS.1770), so Home+ is as
loud as before: each layer is first brought to the same loudness, the two are mixed with equal power,
then the whole is matched to the old tick or OK. Those levels are baked into `sound.c`'s table, two
numbers a sound.

## Played the tvOS way

Apple described these in "Focus Interaction in tvOS 11" (WWDC 2017, session 224).

| tvOS | Home+ |
|---|---|
| A bigger item gets a deeper sound | The Top Shelf and the App Switcher's cards tick 5 semitones lower and ring 15% longer (39 ms); the clock ticks 5 semitones higher and rings 15% shorter; tiles, sheets, the Control Center and Close All are medium |
| Quick moves play softer | Full level when moves come 350 ms or more apart, 7 dB down at 90 ms or less, a straight line in dB between. Every move counts, including those too quick to tick (one tick per 60 ms at most, as before) |
| The sound follows the focus | Panned by the focused item's centre across the screen, from −0.6 at the left edge to 0.6 at the right: at an edge, the near side is 2.6 dB up and the far side 7.2 dB down. Equal power, and in the middle each side is as loud as the old mono sound. The App Switcher's card, sheets and the Top Shelf are in the middle |

OK plays from where the focus is too, at its full level and medium size.

## How it's built

- `native/src/sound.c` keeps the old shape: the sounds are made at start-up (about 1 ms on a Mac), the
  device opens on the first sound and closes after 30 quiet seconds. It now plays in stereo. A voice is
  a few partials gliding into their note, a short attack and a little low-passed noise. Each sound is
  two such layers sharing the hits.
- A sound no longer cuts off the one before it. Under the device's lock, `snd_play` takes what the device
  hasn't played yet, adds the new sound from its start and leaves the device the result. An OK is no
  longer cut short by the tick that follows it. (The device takes it through a callback. Up to 0.32.0 it
  waited in SDL's own queue, for which webOS 4's SDL sets aside 67 MB.)
- `focus_tick()` and `focus_x()` (`input.c`) give the size and position of what has focus; every
  `snd_play` passes them.
- The Control Center over other apps (`native/qml/Sounds.qml`) plays the same sounds from WAVs:
  `tick.wav`, `tick-large.wav` for the App Switcher's cards, and `select.wav`. Quick moves are softer
  there too, through `SoundEffect`'s volume. `SoundEffect` can't pan, so they play in the middle. It has
  nothing as small as the clock, so it needs no small tick.
- `tools/make-sounds.py` writes those WAVs from the same numbers and the same maths as `sound.c`.

## Left as it was

The launcher's own Control Center doesn't tick when focus moves within it (it never did); OK there
does.

## Tests

- `native/test/sound_test.c` (in `make test` and `make sanitize`) checks that `sound.c` makes the WAVs'
  samples (within 1, for the C library's rounding; they're identical today), that the small tick is
  sound, and that the mix pans, keeps the power and clips rather than wrapping. A change to the numbers
  in one place and not the other fails it. With SDL's device stood in, it also checks that each sound
  reaches the device whole, added to what it hasn't played yet.
- When this was written, `sound.c` and `make-sounds.py` matched the listening page's own samples exactly.
- Whether it feels like tvOS is for the ear, on the TV.

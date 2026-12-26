# Performance: what the latest Home+ spends, and where it can spend less

Asked for by the owner on 2026-12-25: audit the latest version and make it much faster, snappier and lighter.
Audited: main at 8a204b8 (0.32.0 with pull requests 134, 137 and 145). Brought onto 0.33.0 on 2026-12-26.

## What "100 times faster" can mean

Moving the focus already runs at the screen's 60 Hz on the C3 with no late frames, and a hidden Home+ uses about
0.1% of one core. Nothing can make that 100 times better, and a design that tried would only add risk. What can
improve by 5, 20 or 100 times are single pieces of work that are done again and again for the same result, or in the
wrong place (on the thread that draws, before the first frame). This plan goes after those, in order of what they cost.

**Rules for every step:** the screen looks the same (`compare-screens.py` against the version before); each gain is
measured before and after with the same program; nothing depends on something only one TV has.

## How it was measured

- A benchmark of the launcher's own functions, and the launcher built with counters around its drawing, its textures,
  its texts and its answers (both throwaway, on an Apple Silicon Mac in the preview's container, GCC -O2). Times below
  are from there unless they say C3.
- The C3 numbers are from the owner's earlier runs (October 2026, `perf.c`), not new ones. As a rough scale, the
  Control Center's glyphs took 74 ms there and 11 ms here, so the C3's CPU is taken as about 7 times slower.

## What it costs today: the launcher

| Work | Cost | When |
|---|---|---|
| The home screen's pixels | each is shaded 4.1 times (5 ms of GPU on the C3) | every frame that moves |
| of which the Top Shelf's picture | 3.3 times: a black fill, the picture, three gradients | the same |
| A step in Settings | 12 to 35 texts made anew, 0.3 to 1.3 MB sent to the GPU, 0.7 to 4.3 ms | every key |
| A Settings page with new glyphs | 12 ms (about 80 on the C3) | its first time |
| Drawing a glyph | 0.57 ms, the slowest 1.5 | its first time |
| Cutting a long title to its room | up to 1.4 ms: laid out again for each letter taken off | each time it's made |
| Making the sounds, starting the sound system | 4 to 7 ms and more on the C3 | before the first frame |
| Nine shader programs | 21 ms here (another driver); unknown on the C3 | before the first frame |
| ...one of them, the rim | nothing draws with it | the same |
| A 1920x1080 picture (JPEG) | 31 ms, on a worker | each new title or app |
| A 3840x2160 one | 94 ms, then 23 to shrink it; 715 ms and 39.6 MB on the C3 | the same |
| Sending a picture to the GPU | 2.5 to 8.5 ms on the C3, 35 at a cold start, between two frames | the same |
| Working out an icon's tile (256x256) | 1.6 ms, on a worker | each app, at each start |

## The launcher's steps

1. **The Top Shelf in one layer.** The picture, the black behind it and the three gradients that keep text readable
   become one opaque layer: the shader multiplies the picture by the same gradients. The arithmetic is the same, with
   one rounding where there were five. In a crossfade the second picture is blended over it, darkened by the same
   gradients, which comes to the same as darkening both. High Contrast keeps its own layers.
2. **Texts kept and lighter.** A text asked for again (same font, size, room and words) is the texture made the first
   time: a step in Settings makes only what changed. Textures of texts and glyphs hold one byte a pixel instead of
   four. Those nobody shows are kept up to a limit while Home+ is on screen, and none while it's hidden.
3. **Cutting a title** starts near the letter where it fits instead of at the end.
4. **Glyphs** are sampled fully only where a shape's edge passes; a test holds them to the slow way, pixel for pixel.
   Settings' glyphs are made at rest, as the Control Center's are.
5. **The first frame sooner.** The service is asked while the window opens; a shader program is made when it's first
   needed or at rest, one at a time, as are the glyphs and the sounds; the rim's goes. The start's own timings go to the
   log, so the next step can be chosen from a TV's numbers. (Opening the sound device stays on the main thread until
   one says how long it takes: "perf: sound".)
6. **Pictures.** The TV's own libjpeg (libjpeg-turbo, `libjpeg.so.62`, in every firmware from webOS 4.0 on that
   webOSbrew has data for) decodes them where it's there, straight to about the size they're shown at, a row at a time
   into the shrinking: a large one is never whole in memory, and two can be decoded side by side. stb_image, now with
   its NEON code on, reads what isn't a JPEG, one that's broken or odd, and all of them where the library isn't there.
   A big picture goes to the GPU in strips, as many as fit in 2 ms of a frame, while something moves.
7. **An icon's tile** without the work on pixels that are plain background, in one pass down the icon. A test holds it
   to the slow way, bit for bit.

## What it costs today: the service

| Work | Cost | When |
|---|---|---|
| Continue Watching, an app's titles | the server's own time, a few tenths of a second to many | each return to Home+ |
| The Control Center's state | six luna calls, one for each setting on show and HyperHDR's, waited for | each opening, and after each press |
| The key's way to the service | a shell, `cat` and `curl`, or `luna-send` | each press, where LG Input Hook has the keys |
| webOS's app list | asked anew for each of three requests | each return |
| A new connection for each request | two trips to the server and 0.8 ms of CPU here (perhaps 5 on the C3) | each picture, each channel of YouTube's |
| Reading a big answer's JSON | on the one thread that answers everybody | a library of 2,000 titles is 2 MB |
| All 15 languages' files | read for each answer that needs one | each open of Settings |
| A video frame for the overlay's glass | up to ten a second, also of a picture that stands still | while the panel is open |

Steps: the last lists are given at once and asked again behind (`kept.c`), in a file for the next start; a press in the
Control Center is answered as soon as the TV has done it; the panel over other apps opens with the last state known; the keys
run a program of 10 KB that does nothing else (`homeplus-key`); one app list for all; https connections kept for 8 s;
JSON read on the workers; a still picture captured once a second; the port open before the rest is made ready; the long
poll 55 s instead of 15, and an event where the launcher asked every minute (updates); memory given back after 10 s with
nothing to do.

## What it costs today: the panel over other apps (QML)

Its glass was three layers and its shade over the whole screen; Settings made every row anew for each page; a step down a
list changed the look of all rows. Now: one pass for a glass, the shade at an eighth of its size, rows kept, and only the two rows a
step touches are drawn anew.

## Starting up

Asked for by the owner on 2026-12-26: the start counts too. Where the time goes, from what the C3's own logs say of five
power-ons between 2026-12-18 and 12-22 (0.30.0 and 0.31.1, before this work, all with Home Chooser; four came up on LG's home,
one on an HDMI input; seconds after power-on, about one either way):

| | |
|---|---|
| Homebrew Channel runs Home+'s boot script | 24 to 27 |
| Home+'s service is up, and LG's home on screen | 1 second later (2 to 5 with the Node service) |
| Home Chooser is ready, and tells LG's home to close | 36 to 43 |
| LG's home is gone: webOS takes 7 to 10 s over it | 46 to 53 |
| Home Chooser's gate opens Home+, which webOS lets it do 1 to 2 s after that | 48 to 55 |
| Home+'s window is up (`native up`) | about 1 second later |
| Home+ is on screen | 0.2 to 0.4 s later: 49 to 56 |

So about 20 of these 50 seconds are between Home+ being able to start and being asked to. Home+'s own part is the second
before its service is up and the one or two before its first frame:

- **The boot script** had Homebrew Channel check the elevation first, a Node program, at every start-up. A service stays
  elevated, so that comes last now, but where webOS's own file for the service still has the jail in it. It's what counts
  without Home Chooser, where the service opens Home+ itself the moment it's up.
- **The panel's preload** (LG's compositor reads its files 20 s after the service's start) fell in the very second Home+ came up
  in one of three of these, and the compositor makes Home+'s window on the same thread. It waits now until an app has been in
  front for five seconds, for a minute at most.
- **The launcher** asks the service before it has a window, and makes a shader program as it's first drawn with. That doesn't
  bring the apps up sooner on the Mac: 160 ms after the start where it was 166 with a graphics driver that draws nothing, 796
  where it was 769 with one that draws in software (medians of ten, the two versions in turn). Nearly all of the first is the
  window; most of the second is that driver's own work on the shader programs. What a TV's takes is in its log now.
- **The Top Shelf** is what's there sooner: last time's lists are given at once, where each took as long as its server did, and
  before the TV's network is up there was none.
- **Before the network is up and the clock is set** (in one start-up in the C3's logs Home+ was on screen for nine seconds by then)
  two things went wrong, found on 2026-12-26 by playing such a start with both programs. The pictures of last time's titles,
  which couldn't be had yet, never came, as the list turned out to be the same; and the clock, as before this work, could stay
  wrong for a minute after it was set. Now the launcher asks again by itself for a picture that couldn't be had, 2 s later and
  then after twice as long each time (64 s at most; not for one its server doesn't have); and the clock is looked at each second
  until it's set. (Having the service say when a list can be had again, tried first, left out too much: an app's own titles, which
  webOS lists with no network; a picture that failed after that; the titles of an app the focus had left.)

**The owner's to decide:** Home+ could open itself at power-on when Home Chooser has it as the home app, as it does without Home
Chooser, and as Home Chooser does 20 s later. By these logs it would be on screen about 30 s after power-on instead of about
50. Since 0.26.0 Home+ leaves the start to Home Chooser on purpose, so this isn't done here.

## What came of it

On an Apple Silicon Mac, before and after with the same program. **None of it has been on a TV yet.**

| | Before | Now | |
|---|---|---|---|
| A text asked for again (each step in Settings: 12 to 35) | 24 to 166 µs | about 0 | |
| Cutting a 290-letter title to its room | 1,448 µs | 133 µs | 11x |
| All 35 glyphs at 128 px | 80 ms | 20 ms | 4x |
| A text's or a glyph's memory on the GPU | 4 bytes a pixel | 1 | 4x |
| ...all the launcher's, with the home screen up, and with Settings (the rest is pictures and what glass is made of) | 7.7 MB, 8.7 MB | 7.0 MB, 7.3 MB | 1.1x, 1.2x |
| The home screen's pixels, each shaded | 4.1 times | 1.8 times | 2.3x |
| ...at the busiest moment of a move | 5.2 | 3.1 | 1.7x |
| What a backdrop draws | 0.88 screens | 0.31 | 2.8x |
| A key's way to the service, LG Input Hook's | 22 ms | 12 ms | 1.8x |
| The next https request to a server, CPU | 0.81 ms | 0.06 ms | 13x, and two trips to it less |
| What the service holds after twelve answers of 2,000 titles (64-bit; it starts at 3.2 MB) | 24.1 MB | 5.7 MB, after 10 s | 4x |
| The panel over an app, CPU a frame (software drawing) | 65 ms | 53 ms | 1.2x |
| ...its Settings, over an app with no picture | 143 ms | 103 ms | 1.4x |
| ...a step down their list | 2.1 ms, the longest 58 | 0.4 ms, the longest 3 | 5x, 19x |
| A 3840x2160 JPEG, to the 1920x1080 it's shown at, CPU | 95 ms | 19 ms | 5x |
| ...the memory it takes meanwhile (handed back as on the TVs' 32 bits) | 46 MB | 10 MB | 4.5x |
| ...a progressive one | 148 ms, 69 MB | 56 ms, 34 MB | 2.6x, 2x |
| A 1920x1080 JPEG | 18 ms | 6.6 ms | 2.7x |
| An icon's tile (256x256, a logo on one colour) | 1.6 ms | 0.34 ms | 4.6x |

The rest is waiting that's gone, which a table of milliseconds doesn't show: the Top Shelf, the Control Center and its
panel are there with what was last known, and put right when the answer comes.

## Measured, and not done

- config.json kept in memory: reading and parsing it is 8 µs a request.
- Its save off the service's one thread: how long a TV's disk takes isn't known, and the quick way (rename first, sync
  later) is safe only on some file systems, with the owner's sign-ins in the file. A save of 50 ms or more is logged now.
- A lower priority for the threads that decode pictures: beside two of them, two other busy programs and on four cores, no
  frame came late either way, and on a TV that's busy, as one just turned on is, the icons would come later.
- Letting go of OpenSSL's certificates while idle: 0.7 MB, for 14 ms (about 100 on the C3) at the next request.

## For the TV to say

The snapshot behind the panel over an app that plays no video (`DISPLAY`) may have the panel itself in it, as it opens sooner now:
look for its ghost in the glass. How long the sound device takes to open, at the first quiet moment. A cold start, and a
return with perf logging on. Whether the TV's libjpeg can be opened from Home+'s jail, and how long it takes a picture:
`perf: pictures:` says both. A save's line in the log, if there is one. The boot script's new order: when the service was up
and when Home+ came on screen (`homeplus-boots.log`), and that the service was elevated by then.

## Left alone, and why

- The hidden wait of 100 ms: it's how LG's SDL hears the Home button, and it costs 0.1% of a core.
- Compressed or 16-bit pictures: a quarter to an eighth of the memory, but blocks and bands an OLED shows.
- Springs and fades: shorter ones would feel quicker, but how Home+ moves is the owner's design.
- Keeping the shader programs' compiled form on disk: it needs the service to store it (nothing known here says that the
  launcher has a folder of its own that outlives a restart), so it waits for the C3's start-up timings (step 5). From a launch to `native up`, with all nine
  made on the way, took 0.36 to 0.48 s there in October, so it can't save more than a part of that.
- The panel over other apps: a long name that scrolls redraws the panel at 60 a second (`Marquee.qml`), and it slides in
  over 450 ms, where 320 would feel quicker. Both are how it looks, so the owner's to say.
- The guard of Default Home looks every 2 s: it costs next to nothing, and it's what brings LG's home back.

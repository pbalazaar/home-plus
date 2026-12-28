# Performance: what the latest Home+ spends, and where it can spend less

Asked for by the owner on 2026-12-25: audit the latest version and make it much faster, snappier and lighter.
Audited: main at 8a204b8 (0.32.0 with pull requests 134, 137 and 145). Brought onto 0.33.0 on 2026-12-26, and tried on the C3
that day ([what came of it there](#on-the-c3)).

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
   log, so the next step can be chosen from a TV's numbers. (Opening the sound device stays on the main thread: 6 to 10 ms on
   the C3, "perf: sound" in the log, at the first quiet moment.)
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
  in one of three of these, and the compositor makes Home+'s window on the same thread. Waiting until an app had been in front for
  five seconds, as this work did first, wasn't enough: on the C3 Home+ stood still for 0.4 s in the middle of a move. That's
  nothing new, only easier to meet the sooner Home+ is there: where Home Chooser isn't installed it has always come some 19 s after Home+.
  Now it's done while nobody's at the remote. Home+ is asked and says so, 5 s after the last press, with nothing moving and the Top
  Shelf not about to turn; another app can't be asked, and is most likely being watched once it has been in front for five minutes. Who opens
  the panel before either waits those 0.4 s then, once.
- **The launcher** asks the service before it has a window, and makes a shader program as it's first drawn with. That doesn't
  bring the apps up sooner on the Mac: 160 ms after the start where it was 166 with a graphics driver that draws nothing, 796
  where it was 769 with one that draws in software (medians of ten, the two versions in turn). Nearly all of the first is the
  window; most of the second is that driver's own work on the shader programs. On the C3 Home+ is in front 0.5 s after it's
  opened, where it was 0.7: the apps are drawn 330 to 450 ms after its start, 180 to 240 of them for seven or eight shader programs.
- **The Top Shelf** is what's there sooner: last time's lists are given at once, where each took as long as its server did, and
  before the TV's network is up there was none.
- **Before the network is up and the clock is set** (in one start-up in the C3's logs Home+ was on screen for nine seconds by then)
  two things went wrong, found on 2026-12-26 by playing such a start with both programs. The pictures of last time's titles,
  which couldn't be had yet, never came, as the list turned out to be the same; and the clock, as before this work, could stay
  wrong for a minute after it was set. Now the launcher asks again by itself for a picture that couldn't be had, 2 s later and
  then after twice as long each time (64 s at most; not for one its server doesn't have); and the clock is looked at each second
  until it's set. (Having the service say when a list can be had again, tried first, left out too much: an app's own titles, which
  webOS lists with no network; a picture that failed after that; the titles of an app the focus had left.)

**Those 20 seconds** were left to the owner to decide, as Home+ leaves the start to Home Chooser on purpose since 0.26.0. They
decided on 2026-12-26: Home+ opens itself at power-on where Home Chooser is about to open it. That's a change of its own, on
top of this one: [A quicker start with Home Chooser](2026-12-26-start-with-home-chooser-design.md).

## What came of it

On an Apple Silicon Mac, before and after with the same program:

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

### On the C3

On 2026-12-26, by the same scripts (arrows, Back, and the Settings key's own bind), first on 0.33.0 and then on this work, with a
change of its own on top that only a power-on meets (Home+ opens itself where Home Chooser would later). The wallpaper was a picture
from an Immich album.

| | 0.33.0 | Now |
|---|---|---|
| Home+ opened while closed: in front after | 682, 712, 781 ms | 535, 504, 506 ms |
| ...its CPU in the first 4 s | 1220, 1210, 1280 ms | 1130, 970, 960 ms |
| The panel over YouTube: on screen after the key | 656, 460, 438 ms | 205, 338, 333 ms |
| ...CPU for those three, the service's and LG's compositor's | 130, 1840 ms | 60, 1580 ms |
| The Settings key's script (medians of six) | 20 ms | 9 and 12 ms |
| Along the first row and back: CPU, the launcher's and the service's | 2170, 410 ms | 1580, 210 ms |
| Three rows down and up: the launcher's CPU | 870 ms | 600 ms |
| Settings' sections, down and up | 410 ms | 280 ms |
| The wallpaper's picture, decoded | 434 ms, 21 MB held | 137 ms, 9 MB |
| `/api/apps`, `/api/control` (medians) | 28, 42 ms | 6, 23 ms |
| Woken in 30 s at rest, the launcher and the service | 71, 13 times | 17, 1 |

- **The same as before**: 59 to 60 frames a second, and some 30 ms at worst from one to the next; a return from an app, drawn within 11 ms;
  memory (the launcher 74 and now 81 MB on the home screen, 55 and 53 hidden; the service 9 and 8).
- **Worse**: Home+'s own Control Center, opened and closed three times, took the launcher 950 and 980 ms of CPU where it took 860.
  Why isn't known: on the Mac both draw the same frames for it, with the same work for each.
- **The compositor held up** by the panel's preload for 411 ms, found here ([Starting up](#starting-up)). Under the rule it has now,
  tried there the same day, 48 presses along the first row from 14 to 33 s after the service's start put it off until 5.0 s after the
  last of them. The longest gap between two frames of those moves was 103 ms, once (17 is usual); what that was isn't known.

These are single runs, minutes apart, on a TV that does other things too. A minute after the next install the panel took 540, 305 and
415 ms to open; a minute later, 218.

## Measured, and not done

- config.json kept in memory: reading and parsing it is 8 µs a request.
- Its save off the service's one thread: how long a TV's disk takes isn't known, and the quick way (rename first, sync
  later) is safe only on some file systems, with the owner's sign-ins in the file. A save of 50 ms or more is logged now.
- A lower priority for the threads that decode pictures: beside two of them, two other busy programs and on four cores, no
  frame came late either way, and on a TV that's busy, as one just turned on is, the icons would come later.
- Letting go of OpenSSL's certificates while idle: 0.7 MB, for 14 ms (about 100 on the C3) at the next request.

## What only a TV could say

- The snapshot behind the panel over an app that plays no video (`DISPLAY`) could have had the panel itself in it, as it opens
  sooner now: there was no ghost of it in the glass, over YouTube's own screen.
- The TV's libjpeg can be opened from Home+'s jail: it read 17 of the 25 pictures of one run along the first row.
- With the boot script's new order the service was up, as root, in the second the script began, 25 s after power-on.

Still to say: how long the TV takes to save config.json (nothing was changed in these runs). 50 ms or more, and it's in the log.

## Left alone, and why

- The hidden wait of 100 ms: it's how LG's SDL hears the Home button, and it costs 0.1% of a core.
- Compressed or 16-bit pictures: a quarter to an eighth of the memory, but blocks and bands an OLED shows.
- Springs and fades: shorter ones would feel quicker, but how Home+ moves is the owner's design.
- The panel over other apps: a long name that scrolls redraws the panel at 60 a second (`Marquee.qml`), and it slides in
  over 450 ms, where 320 would feel quicker. Both are how it looks, so the owner's to say.
- The guard of Default Home looks every 2 s: it costs next to nothing, and it's what brings LG's home back.

## The shader programs, kept (2026-12-28)

What was the next step for the launcher's own start: on the C3, 180 to 240 of its 330 to 450 ms are the driver compiling
seven or eight programs. The C3's driver can hand out their compiled form. Measured there on 2026-12-28, ten starts from closed, in
turn with the file deleted and with it (medians, and the range; from the start of Home+'s own program):

| | Compiled | Kept |
|---|---|---|
| Apps on screen | 424 ms (336 to 484) | 174 ms (162 to 202) |
| Making the programs | 261 ms (201 to 315) | 3 ms (2 to 6) |

Not measured: webOS's own time to launch it, which comes on top, and a start after power-on.

- At rest, once every program is made and the apps are there, the launcher asks the driver for them, one at a time between
  frames, and posts one file to the service (`POST /api/shaders`), which puts it beside the API token (`shaders.bin`), as the
  launcher can't write there. No waiting for the disk: a file that's cut short is found out and made again. An update of Home+ may
  replace the folder: then the first start after it compiles, as every start did.
- The next start reads it (1 MB at most; nine programs are 49 KB on the C3, 74 with Mesa) and lets go of it once
  all of them are made. A start with nothing to save asks the driver for nothing and writes nothing.
- They're compiled from their source, as before, when: the driver has no `GL_OES_get_program_binary` (or OpenGL ES 3) or
  no format for it; there's no file; it's for another source or driver (vendor, renderer and version are in its key); its sum is
  wrong; or the driver refuses one (then the rest aren't tried either).
- A driver that crashes on its own programs would end every start. So a mark is left in /tmp while they're tried
  (`homeplus-shaders.trying`), and a start that finds it compiles. After three refusals or such starts the file
  only says to leave it alone, until Home+'s shaders or the driver change, so nothing is written over and over.
- With Mesa's software driver, its own cache off, one run each: 8 programs in 66 ms compiled and 9 ms from the file, and the
  same picture to the last pixel. That says that it works, nothing about the C3.

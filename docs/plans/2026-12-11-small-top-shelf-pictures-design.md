# A picture too small for the Top Shelf, as a card

Approved by the owner on 2026-12-11, from pictures of four ways to show one: the first, a card beside the
title's words, near its own size.

## Goal

A title whose picture is too small for the screen looks good in the Top Shelf, whichever app it's from and
wherever the TV is, with no new source of pictures. Netflix gives Home+ only thumbnails of about 380×215, and
someone without a TMDB key has nothing larger to put in their place.

**Not doing:**
- Fetching a larger picture. Providers' title pages are out (the owner turned them down in pull requests 60 and
  98), and so is a TMDB key of Home+'s own: people bring theirs.
- Anything to a picture that's large enough, or to an app's own artwork. They're drawn as before.
- Upscaling or sharpening. It can't bring out what isn't in the picture, and the GPU is PicCap's and HyperHDR's
  too.

## What was found

- **Why it looks pixelated.** The Top Shelf draws a title's picture over all of 1920×1080, however small it is.
  One of 380×215 is stretched five times, and lettering in it comes out giant, cut by the dock.
- **Which ones are small.** Netflix's and other apps' thumbnails, when there's no TMDB picture for the title: no
  key, no match, or Top Shelf Details off. Prime Video's and Disney+'s, when their larger picture can't be had
  (480×270, and 720 to 960×540). A YouTube video's that has none of 1280×720: 640×480 or 480×360, with black bars
  above and below.
- **The right half is free.** The words end at x 955, the top bar at y 108, and the dock begins at y 785. That's
  where an app with no artwork has its tile, large.
- **The blur is there already.** Behind that tile is the app's icon, shrunk to 160×90 and blurred, drawn over the
  whole screen. A network worker makes it as the icon arrives.

## The four

Drawn in the preview from five 380×215 pictures, dark ones and bright ones:

1. The picture as a card, 1.5 times its size, over its own colours, blurred. **Approved.**
2. The same at twice its size. Larger, and softer.
3. The picture larger still, its edges melting into the blur. It cuts through lettering.
4. The blurred colours alone. The picture is lost.

## Design

### Which pictures

A title's picture that filling the screen would stretch to more than twice its size: one under 960 pixels wide,
or under 540 high. Its size decides, not its app.

### The card

- 1.5 times its size, in 16:9, and 760 pixels wide at most. One of 380×215 is 570×321. A picture of another shape
  shows its middle, which leaves out the black bars of YouTube's.
- On the right, ending where the top bar and the dock end, halfway between the two.
- Rounded corners, a soft shadow, and a thin light edge, so that a dark picture has one on a dark background.

Behind it, the whole screen is the picture's own colours, blurred until there's no shape in them and a little
darker than pictures are shown (64%, not 80%), so the card stands out. What darkens the screen behind the words,
the clock and the dock goes over that as before, and the card over it all.

### How it comes and goes

- Stepping through titles, one card dissolves into the next where it is. Between a card and anything else (a large
  picture, an app's tile), the one goes before the other comes.
- It goes as you scroll down to your apps, and makes way for the Control Center.

Apart from the dissolve, that's what an app's large tile does.

### In the code

- `native/src/picture.c`, new: whether a picture is small, where its card goes, and its blurred copy. It touches
  neither the GPU nor the launcher's state, so it has a test of its own.
- The copy is made by the network worker as the picture arrives (`net_prepare()`, as an icon's tile is), and
  `results.c` uploads it.
- The copy belongs to the picture's texture (`soft` in `Tex`) and is freed with it. A title's picture changes hands
  in several places (a carousel refreshed, a picture held while it fades out, pictures let go while Home+ is
  hidden), and none of them needs to know there are two.
- `shelf.c` draws the copy over the screen where it drew the picture, and the picture as the card. With no memory
  for a copy, the picture is drawn as before.

The service doesn't change, and there are no new words.

### What it costs

Over the whole screen, the copy costs what the picture did. The card comes on top, with its shadow: about a tenth
of the screen. The copy is made once for each picture, off the main thread, and takes 58 KB. While a card
fades (as you scroll down, or open the Control Center), the blurred backdrops are drawn again each frame, as they
are while an app's large tile does.

## Tests

- `native/test/picture_test.c`: which sizes are small; the card's size, and its place clear of the words, the top
  bar and the dock; the copy: a colour comes out as that colour, darker, and a hard edge comes out smooth.
- Preview: two scenes, a title with a 380×215 picture, and the Control Center open over it. `check-screens.py`
  wants detail on the card and none around it, which the code before this fails.
- Every other scene, before and after (`compare-screens.py`): the same.

## Not checked without a TV

How the card looks on the panel from where people sit, and what it costs the TV's GPU.

# Wallpaper: a picture of your own behind apps with no artwork

Asked for in issue 116. Approved by the owner in conversation on 2026-12-18:
- one picture, sent from a phone through the page the keys use; several pictures and an Immich album are
  left for later;
- with a TMDB key, a switch in Settings says whether apps with no artwork show the wallpaper or Trending Now.

What the owner wasn't asked is decided here and his to change: the name (Wallpaper), the rows' place and
words, that the picture is cut around its middle, that its page has no big tile, and that Remove Wallpaper
doesn't ask first.

## Goal

Someone picks a photo on their phone, and the Top Shelf shows it behind every app that has no artwork of its
own (Homebrew Channel, a browser, LG's apps with their generic backgrounds), where today there's the glow made
from the app's icon.

**Not doing:**
- several pictures, or one that changes: one picture, replaced by the next one sent;
- Immich, or any other server to fetch pictures from;
- a picture per app;
- moving the cut by hand: a picture that isn't 16:9 keeps its middle, and the phone shows the cut before it's sent;
- a picture from a USB stick or an address: the TV would have to shrink it (below);
- the wallpaper behind an app that has artwork, or in place of a title's picture.

## What was found

- **What an app with no artwork shows.** Its own page: the glow (`PIC_GLOW`: the icon blurred, with its tile
  large on the right). With a TMDB key, Trending Now instead (`tmdb.featured(app, hasArt)`): the service gives
  those titles only to an app with no artwork, and the glow is then seen only behind a title with no picture
  (`PIC_COVER`).
- **A phone's photo is too big for the TV.** 12 megapixels is 48 MB decoded and 48 megapixels 190 MB; the
  launcher decodes within 64 MB, nothing over 16 megapixels, and the service takes no picture over 8 MB. The
  service can't shrink one: it has no decoder and no dependencies, on Node 8 to 20. A phone's browser can, with
  a canvas, and a photo cut to 1920×1080 is a few hundred KB.
- **The keys page fits.** A link on the local network at a path of 128 random bits, open for ten minutes and
  closed once used, shown on the TV as a QR code. Its forms are plain HTML: the wallpaper's is the first with a
  script (the page sets no content security policy).
- **A full-screen texture is about 8 MB** on the C3's GPU. An app's own artwork is let go of while Home+ is
  hidden, unless it's the one on show (`release_images()`).
- **The launcher asks again** about an app's Top Shelf when the service says `featured` (YouTube's
  subscriptions do it): an app's titles can go, and its own page come back.

## Design

### Settings

Two rows in Display & OLED, after Top Shelf Details:

| Row | Value | OK |
|---|---|---|
| Wallpaper | Off, On | Off: the sheet with the QR code. On: a sheet with Choose Another Picture and Remove Wallpaper |
| Apps Without Artwork | Wallpaper, Trending Now | changes it (Left and Right too) |

Apps Without Artwork is there only with a wallpaper and a TMDB key: without either there's nothing to choose
between. It starts on Wallpaper: someone who has just sent a picture expects to see it.

The QR sheet is the keys': "Send a Picture from Your Phone", the code, Cancel. When the picture is in, the
sheet closes on its row, which says On, and a toast says "Wallpaper saved". Remove Wallpaper doesn't ask
first: the picture is still on the phone it came from.

### The phone's page

The keys page, opened with `{"for": "wallpaper"}`: a file field (`accept="image/*"`), and once a picture is
chosen, the picture as the TV will show it and a Send to TV button. A picture the browser can't open, or one
too small, is said so there, and another can be chosen. The script:

- draws the picture on a canvas, cut around its middle to 16:9 and no larger than 1920×1080 (a smaller
  picture keeps its size; one under 640×360 is turned down), asking the browser for its best smoothing
  (`imageSmoothingQuality`: the default is "low", and a photo is shrunk to half or less);
- takes the canvas as a JPEG (quality 0.9, and 0.7 if that's over 3 MB);
- posts it to the page's own address as `image/jpeg`, and says what the service answered.

The cut's arithmetic is one function of the service's (`cut()` in `wallpaper.js`), written into the page as
it is, so the tests run the very code the phone does.

Sent, the page says so and closes, as it does when keys are saved. Without scripts it says it needs them.

### The service

`service/wallpaper.js` keeps one file, `wallpaper.jpg` beside config.json (0600; Remove Home+ deletes the
folder), and its version, the first 16 hex digits of its SHA-1:

- `save(buffer)` takes only a JPEG whose header says baseline or progressive, 1 to 1920 wide and 1 to 1080
  high, of 4 MB at most (the page stops reading past that). It reads the size from the JPEG's frame header
  itself. The file is written beside the old one and renamed over it.
- `remove()`, `status()` (`{ set, path }`, the path `/wallpaper/<version>`), `read(version)`.

Routes, with the API's token as every route but `/api/status`:

- `GET /api/wallpaper`: its status. `POST /api/wallpaper {"remove": true}` removes it.
- `GET /wallpaper/<version>`: the picture, only under its current version (a new picture is a new address,
  and a request for the one before finds nothing).
- `GET /api/apps` says `wallpaper` too (the path, or ""), so the launcher knows before it draws its first page.

Events: `wallpaper` when one is saved or removed (the launcher then asks `/api/wallpaper` where it is, and
asks again about its apps' Top Shelf, since Trending Now comes and goes with a wallpaper); `featured` when Apps
Without Artwork changes: what those apps' Top Shelf holds has changed.

`/api/featured`: an app with no artwork counts as having some while there's a wallpaper and the pref
`appsWithoutArtwork` isn't `"trending"`. So Trending Now goes; what's popular on a service, an app's own
recommendations, subscriptions and Continue Watching stay as they are.

The picture goes from the phone to the TV and nowhere else. Its name and its EXIF data never leave the phone:
the canvas makes a new JPEG.

### The launcher

- A picture kind, `PIC_WALL`: `page_pic()` gives it where it gave the glow, on the page of an app with no
  artwork (`PIC_GLOW`) and behind a title of such an app that has no picture (`PIC_COVER`), once the
  wallpaper's texture is in. It's drawn as an app's artwork is (covering the screen at 80% under the scrims,
  the app's name and hint on the left), with no big tile. An app whose artwork is still on its way keeps its
  glow until that's in: the wallpaper never shows for a moment before a picture of the app's own. Calm Colours
  doesn't darken it, as it doesn't darken artwork: it changes only the glows, which are made from icons.
- One texture, asked for when a page first wants it (`shelf_load()`); a page that will show it waits for it,
  as a page waits for an app's artwork (`page_ready()`). Hidden, Home+ lets go of it unless it's on show or
  on the page Home+ comes back to. One that can't be had leaves the glow, and is tried again once Home+ has
  been hidden.
- Where the wallpaper is comes with the app list (`/api/apps`) and, on the `wallpaper` event, from
  `/api/wallpaper`: a new path drops the old texture (held on screen until the next one covers it, as any
  picture whose owner lets go) and the request for it. Late answers are dropped: a picture's by a generation
  (`S.wall_gen`), the service's by the count of the questions (`S.wall_req`), an app list asked for before the
  last question says nothing about the wallpaper.
- Settings' rows and sheets above; the keys sheet with its own words (`S.keys_for`), closed by the answer that
  says a picture is in, with the toast.

### Settings over other apps

`service/settings.js` has both rows in Display & OLED. Wallpaper opens Home+ on that page, the focus on its
row (the `display` event: the QR code needs Home+'s own screen); Apps Without Artwork changes in place.

## Tests

- `test/wallpaper.test.js`: the module (what `save()` takes and turns down, by the JPEG's own header; the
  file's mode; the version; a picture replaced, removed), `cut()` for wide, tall, small and exact pictures,
  and over the real service: the routes and their token, the page opened for a wallpaper, a picture sent to it
  (kept, said to the launcher, the page closed), one turned down (the page stays), one too large, one sent to
  a page since closed; what `/api/featured` gives an app with no artwork, with and without a wallpaper and
  with the switch either way; the rows over other apps, and the page Home+ is asked for.
- `test/settings.test.js`: the rows over other apps, and when Apps Without Artwork is there.
  `test/qml-sizes.test.js` holds their words to the launcher's. `test/setup.test.js`: Remove Home+ takes the
  picture.
- `native/test/state_test.c` (`test_wallpaper()`): which pages show it, a page waiting for it, a picture
  replaced while on show, answers that come late (a picture's, the service's, an app list's), what's let go of
  while hidden, the rows and the sheets.
- Preview: `HOMEPLUS_PREVIEW_WALLPAPER=1` gives the harness a picture (drawn by `make-assets.py`);
  `HOMEPLUS_PREVIEW_SCENE=wallpaper` renders the scenes alone: Settings' rows, the QR sheet, a picture sent to
  the page as a phone sends it, the home screen with it, the Wallpaper sheet, Remove, Apps Without Artwork
  either way with a TMDB key, and the row asked for from another app's Settings. `check-screens.py` holds the
  pictures to the wallpaper itself.
- The page's script, driven in a browser (headless Chromium at a phone's size) against the service: wide, tall,
  large, exact and small pictures (each kept at the size and cut expected, and shown by the launcher), a
  portrait photo stored on its side with an EXIF tag (kept upright), one too small and a file that's no
  picture (each turned down in words), in English, German, Chinese and Russian. In Chromium the smoothing
  asked for changes nothing (the picture kept is the same, byte for byte); it's there for other browsers.

## Tried on the C3 (2026-12-18)

This branch's build ran on the C3: the row and its QR code (read back from a capture of the screen), a picture
sent from Chromium on a desktop (6000×4000, kept at 1920×1080), one from iOS Safari in the Simulator (a
4032×3024 HEIC from the photo library: Safari hands the page a JPEG) and one from the owner's phone (kept at
1440×810). Each time the sheet closed by itself, with the row at On and the toast. Started cold with the
Homebrew Channel first, the first page drawn was the wallpaper (60 fps, one late frame in the first 129). Apps
Without Artwork went to Trending Now and back. With another picture chosen, the address before answered 404
and the launcher's GPU memory was what it had been (58.5 MB, the wallpaper one 1920×1080 texture of it).

What it showed: the Top Shelf follows the focus in the first row only, so only an app there has a page. On the
C3 each of those six has artwork or titles of its own, and a wallpaper saved from a phone changed nothing on
the home screen until an app with neither was put first. Whether the wallpaper should show elsewhere too is
open, and the owner's to decide.

Not tried: the sheet's Remove Wallpaper (the picture was removed through the API), the Wallpaper row of
Settings over another app, the pointer, Chrome on Android, and by eye the picture on the panel under the scrims
and what it does to the ambient LEDs.

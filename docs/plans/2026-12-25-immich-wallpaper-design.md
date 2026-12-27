# Wallpaper from an Immich album

Asked for in issue 118 (the idea is from issue 116). Approved by the owner in conversation on 2026-12-25:
- the album comes by its **share link**, pasted on the phone's page: no API key, no album picker;
- the design below, with a trial against two real Immich servers (4.0.1 and 2.7.5) on a Mac.

What they weren't asked one by one was in the design they approved, and is theirs to change: a new picture every
day to start with, landscape photos only, one picture kept on the TV, an album and a phone's picture replacing
each other. Decided here since, and theirs to change too: the words, when exactly a change comes (below), and
that a change Home+ hasn't shown yet isn't followed by another.

## Goal

Someone with an [Immich](https://immich.app) server pastes the share link of one of its albums on their phone, and
the wallpaper is a photo from that album, another one every day.

**Not doing:**
- an API key, or a list of albums on the TV: a share link says which album, and lets the TV see nothing else;
- links that share single photos, and links with a password: each is turned down in words;
- portrait photos, two of them side by side, a moving picture;
- several pictures kept on the TV;
- colours beyond sRGB: a preview in Display P3 (Immich's default for photos that are) is shown as if it were
  sRGB, a little muted, as every picture in the launcher is.

## What was found

Read in Immich's own API descriptions and source, for 1.135, 2.0, 2.7.5, 3.0, 3.4.3 and 4.0.1; what a real server
showed is under "Tried", at the end.

- **A share link** is `<server>/share/<key>`, or `<server>/s/<slug>` for one with a name of its own (2.0 on). The API
  takes that as `?key=` or `?slug=`, and gives a link its own album and nothing else.
- `GET /api/shared-links/me` says what a link is: its type (`ALBUM` or `INDIVIDUAL`), the album's id and name. One that
  has expired or gone is a 401, and so is one with a password ("Password required"). Only this call minds the password:
  the ones below answer without it, so a link that has been given one since is noticed here alone.
- `GET /api/timeline/buckets?albumId=` lists the album's months with how many are in each, and
  `/api/timeline/bucket?albumId=&timeBucket=` what's in one: `id[]`, `isImage[]`, `ratio[]` (its width by its height, the
  photo's rotation counted). They're the calls Immich's own web page makes, in every version read; 3.0 marks them as
  internal, so they may change without notice. The documented search takes a share link only from 3.3 on.
- `GET /api/assets/<id>/thumbnail?size=preview` is the copy Immich makes for its viewer: a JPEG whose short side is 1440
  unless the server's admin picked another size, so 1920×1440 for a 4:3 photo and 2560×1440 for a 16:9 one, and never
  larger than the photo. `edited=true` (3.0 on) asks for it as edited in Immich. The admin can have previews made in
  WebP, or from 4.0 in JPEG XL.
- **The launcher opens them.** It takes a JPEG of 16 megapixels at most, decodes within 64 MB and shrinks what it
  decodes to the screen. What stood in the way is the service's own rule, a wallpaper no larger than 1920×1080, which
  is about a phone's photo. It can't open WebP or JPEG XL (`stb_image`).

## Design

### On the phone

The Wallpaper page (`{"for": "wallpaper"}`) gets a second form under the picture's: a heading, a field for the link, and
**Use This Album**. It's plain HTML; the page's script only says "Checking…" on the button while the TV looks (and lets
it be pressed again when the browser goes Back to the page as it was left, as Safari does).

The TV tries the link at once: which album it is, what's in it, and the first picture, which has to arrive and be one
the launcher opens. Only then is anything kept. The answer is the page again: saved, or the reason, with the link still
in its field. The reasons:

| What happened | What it says |
|---|---|
| no `/share/` or `/s/` in it | That isn’t the share link of an Immich album |
| no answer in 10 s, or a 5xx | Home+ couldn’t reach that server |
| a certificate of the server's own | This TV doesn’t trust that server’s certificate |
| 401 | That share link has expired, or was deleted |
| 401, "Password required" | That share link has a password. Home+ needs one without. |
| `INDIVIDUAL` | That link shares single photos. Home+ needs one for an album. |
| something else at that address | That server doesn’t answer as Immich does |
| Immich, but no list of the album | Home+ can’t read albums from that version of Immich |
| no photo wider than tall | Home+ found no landscape photo in that album |
| previews that aren't JPEG | That server’s previews aren’t JPEG, and this TV opens no others |
| all of them under 640×360 once cut | The photos in that album are too small for a TV |
| eight pictures tried, none came | Home+ couldn’t get a photo from that album |

The README says where Immich's admin sets the previews' format. A redirect isn't followed: an `http://` link to a server
that sends browsers on to `https://` "doesn't answer as Immich does", and its `https://` link works.

### On the TV

- The QR code's sheet says that an album will do as well as a picture.
- **New Picture**, a row under Wallpaper: Every 15 Minutes, Every Hour, Every Day (Left and Right, or OK). Only with an
  album. It's in Settings over other apps too, and changes there in place. Home+ looks once a minute whether a new
  picture is due, so a change of the row counts within a minute.
- The Wallpaper sheet names the album and starts with **Next Picture**, which stays on the sheet: OK again is the one
  after. A toast says the picture is on its way and that it changed, or why not.
- A picture sent from the phone takes the album's place, and an album a picture's. Remove Wallpaper forgets the album.

### Which picture, and when

- **Which.** Landscape photos (`isImage`, `ratio` over 1), large enough once cut (the phone page's 640×360) and of no
  more pixels than a 4K screen (33 MB decoded). The order goes round the whole album in steps of about 0.62 of its
  length, a step that shares no factor with the length: neighbours in the list are taken on the same day, so the next
  picture is from another time, and none comes twice before all have. Only the place in the album is kept, so photos
  added later join in; that moves the places, and a picture may then come again early.
- **When.** Every 15 minutes or every hour: that long after the last. Every day: once the TV's own calendar says it's
  another day, so an evening's viewer has a new one each evening. A change that came due while the TV was off is made
  half a minute after the service starts. A clock that isn't set yet (it is once the TV is on the network) changes
  nothing.
- **Not for nobody.** While Home+ is behind another app one change is made, so there's a new picture on the way back; the
  next waits until Home+ has been in front, and that picture's time starts then. And none while the phone's page is
  open for a wallpaper: the launcher takes a change of it then as the phone's picture, and closes the QR code. (The page
  stays open for half a second after a save. What's asked for in that while still comes: the QR code is gone by then.)
- **When it fails** the picture stays, and Home+ tries again after a minute, then ten, then every hour.

### The service

`service/src/immich.c` has the album; `wallpaper.c` keeps the picture as before, one file. `config.json`'s `immich`:
`server`, `key` or `slug`, `album`, `name`, `at` (the place in the album), `asset` (the photo on show) and `changed` (when it
came). `prefs.wallpaperMinutes` is 15, 60 or 1440.

- One job on a worker thread asks everything in turn (which album, its months, a month, the picture), with a copy of the
  album; a month is asked for only when the walk lands in it, 100 of them at most, and eight pictures at most that turn
  out not to fit. All of it has 60 s, 40 with a phone waiting and 15 for Next Picture.
- What it brings is kept only while it's still the job under way (`im->job`): another link, a phone's picture or a removal
  drops it, so of two links sent the later one counts. The phone's page has to be open still, as for Emby.
- Next Picture pressed twice is one change, and both are told. A change that began by itself is dropped for one of Next
  Picture's own: it may take longer than the launcher waits (20 s).
- An album and its picture come together or not at all: config.json is written first, and put back if the picture can't
  be. A phone's picture is kept only if config.json can be written, or the album would bring another after it.
- `wallpaper.c` takes an album's picture by a rule of its own (`wallpaper_save_album()`); a phone's stays at 1920×1080 and 4 MB.
- Nothing of the link, the server or the album's name goes to the log.

Routes: `GET /api/wallpaper` says `album` (its name) beside `set` and `path`, when there's one, and `/api/apps`
`wallpaperAlbum`. `POST /api/wallpaper {"next": true}` answers once the picture has changed, or says why it hasn't.

### The launcher

- `S.wall_from_album`, `S.wall_album` (its name) and `S.wall_minutes`, the row and the sheet above. A new picture comes as
  one from a phone does: the `wallpaper` event, another address, the old one on screen until the new one covers it.
  While Home+ is hidden it's loaded at once and takes the old one's place (~8 MB that isn't held twice), so it's there on
  the way back.
- Apps ask again about their Top Shelf only when a wallpaper comes or goes, no longer at each new picture: which of
  them show Trending Now depends on that alone, and an album's pictures would have them ask every 15 minutes.

## Tests

- `service/test/immich_test.c`: links, the walk (every place once, for each length up to some thousands), when a change is
  due, and the whole against a stand-in server: what it keeps, each reason above, late answers of every kind, the
  waits, a restart, a config that can't be written.
- `test/immich.test.js`: the real service, the phone's form, the routes, the rows over other apps, what's in the log.
- `native/test/state_test.c`: the row, the sheet, Next Picture and its answers.
- Preview: `HOMEPLUS_PREVIEW_IMMICH`, a stand-in Immich in the harness (`tools/native-preview/immich.js`, the tests' too),
  and its seven scenes in `wallpaper`'s.
- Two real servers in Docker, 4.0.1 and 2.7.5, with photos made for it.

## Tried

On 2026-12-25, both servers in Docker on a Mac, the service's own program (built for the Mac) asking them, and the form
posted as a browser posts it. Both versions did the same:

- **Links:** a plain one, one with a name of its own and one that hides the photos' details were each saved, and so was
  one behind a proxy in a folder, and one with words around it, in an album called `Wände & “Holiday” <2026>`. One with
  a password, an expired one, one for single photos, and those for an empty album and for one of small photos were each
  told so, in 15 to 130 ms.
- **Pictures:** all six landscape photos in turn, then round again: 4:3, 3:2, 16:9, a PNG, one that's landscape by its
  EXIF rotation alone, and a portrait cropped to landscape in Immich. A change took 20 to 570 ms. Progressive JPEGs (an
  option of the admin's) open in the launcher's decoder too.
- **Previews in WebP** (2.7.5) **and JPEG XL** (4.0.1): the link is turned down and nothing kept; with an album there
  already, Next Picture says why and the picture stays. Back on JPEG, it goes on.
- **A server that's off, or says nothing:** "couldn't reach" after 5 ms, or 10 s; the picture and the album stay, over a
  restart too, and the next picture comes once it's back.
- **HTTPS** with a certificate of its own: turned down as untrusted; once that certificate is trusted, a
  picture (by a small program around the service's own code: the harness sends the service's HTTPS calls elsewhere).
- **The launcher** (Linux, in the preview's container) with 4.0.1's own photos: the QR code closed on the first, Next
  Picture, the home screen, and the rows below the first.
- In the log: nothing of the link, the server or the album.
- **The page** in headless Chromium at a phone's size, in English, German, Russian and French, and in Safari on a
  simulated iPhone (against the stand-in server): links turned down with their reason, then one saved.

What that showed and the tests hadn't: Next Picture right after a save was refused, as the phone's page counted as open
for half a second more; and in Safari, Back after a link that was turned down gave the page as it was left, its button
stuck on "Checking…". Both are put right, with a test each.

Not tried: a TV, a phone itself, Immich before 2.7.5 (its API was read down to 1.135), an album of thousands of
photos on a real server.

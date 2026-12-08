# About: Home+'s page and a compatibility report, from the TV

Approved by the owner in conversation on 2026-12-08:
- two rows in Settings → About, each opening a sheet with one QR code: Home+'s page on GitHub, and the
  compatibility report's form;
- About's notices move to a sheet of their own (Acknowledgements);
- a support link (a tip jar) stays on GitHub, out of the launcher.

## Goal

Someone with Home+ on their TV and a phone in their hand can reach the project (the guide, the source, new
releases) and say how Home+ runs on their TV, without typing an address. Home+ has been in the Homebrew
Channel's list since 2026-12-05, and someone who installs it from there needn't ever see the GitHub page,
where the reports in [COMPATIBILITY.md](../../COMPATIBILITY.md) come from.

**Not doing:**
- a QR library in the launcher: the service draws the code (`service/qr.js`), as it does for the keys page;
- any address but Home+'s own two: nothing a caller sends is ever encoded;
- the TV's model and firmware filled in on the form: the service knows only the webOS release, and the form
  asks for what About This TV shows;
- opening Home+ straight on one of the sheets from Settings over another app: its rows open Home+ on About,
  as Remove Home+ does;
- a support link in About. The README promises no sponsored rows or tiles, and About's first screen is for
  what helps the project now, which is reports. It can go on the GitHub page, which the first code opens.

## What was found

- **About's text was two lines too long.** It had seven lines, and a sheet draws five (`SHEET_BODY_LINES`):
  "Streaming availability data from JustWatch." and "Uses YouTube API Services: youtube.com/t/terms" have
  never shown in the launcher. Settings over other apps showed YouTube's line, and neither JustWatch's nor the
  last remote key.
- **Room.** With five lines of text About fits three rows above the hint; with three lines, four (measured
  on the preview: a row is 96 px with a 12 px gap, a line of text about 39 px). The list scrolls, as
  Accounts' does.
- **The form takes a value in its link.** GitHub fills a field of an issue form from a query parameter named
  for the field's `id`. Tried signed in, in a browser: `.../issues/new?template=compatibility.yml&version=0.27.0`
  opens "TV compatibility report" with 0.27.0 in "Home+ version". Nothing was submitted.
- **How big the codes are.** The project's address is 38 bytes: a version 3 code, 37 modules across with its
  margin, 8.8 px a module on the sheet's 360 px card. The form's, with a version like 0.27.0, is 91 bytes:
  version 6, 49 across, which on that card would be 6.6 px. On a 420 px card it's 7.8 px, as the keys page's
  code is (version 4, 7.9 px).

## Design

### About

Its text is three lines: the version and whether Home+ is set up, the last remote key it ignored, and the
licence with the project's address. Its rows:

| Row | OK |
|---|---|
| Check for Updates | as before |
| Automatic Update Checks | as before |
| Home+ on GitHub | a sheet: "Scan this with your phone, or go to github.com/pbalazaar/home-plus", and the code |
| Compatibility Report | a sheet: what the code is for, that the form is on GitHub with the Home+ version filled in and needs an account there, and the code, on the bigger card |
| Acknowledgements | a sheet with the four notices: not affiliated with LG and the others, TMDB's, JustWatch's, YouTube's |
| Remove Home+ | as before, still last |

Each sheet has one button, Done. Done and Back go back to About, on the row that opened the sheet.

Two rows and two sheets, not one sheet with both codes or a button that swaps them: a phone's camera takes
whichever code it sees first, and "Compatibility Report" is then on About by name, where someone looking for
it finds it. Both are the sheet a sign-in already uses.

The address is in the sheet's words, above the code, as the sign-ins have it ("Scan this with your phone, or
go to ..."). The big line under a code is the sign-in's code, and the launcher takes a sheet that has one for
a sign-in. The form's address is too long to read out, so that sheet has none: the project's page leads to it.

### The service

`service/about.js` holds the two addresses and draws either as a PNG (`qr.png`, 10 px a module):

- `project`: `https://github.com/pbalazaar/home-plus`
- `report`: `https://github.com/pbalazaar/home-plus/issues/new?template=compatibility.yml&version=<its own version>`

`GET /api/about/qr/project` and `/api/about/qr/report` answer with the picture; any other name is a 404. The
name picks one of the two (an own-property lookup); nothing else in the request is read. It needs the API's
token, as every route but `/api/status` does.

### The launcher

Two actions in `actions.c`, built as Remove Home+'s question is: `ACT_ABOUT_CODE` (0: the project, 1: the
report) opens the sheet, asks for the picture (`TAG_QR`, as the keys page does) and sets the card's size;
`ACT_ABOUT_NOTICES` opens Acknowledgements. No new drawing.

### Settings over other apps

`service/settings.js` has the same three rows, in the same place. OK on one opens Home+ on About. Its text
is the version line and the licence line.

## Tests

- `test/about.test.js`: the two pictures are `qr.png` of exactly those addresses, by the module and over the
  API on the real service; other names, longer paths and names of `Object.prototype` are 404s; a query or a
  posted body changes nothing; no token, no picture; the form's file and its `version` field exist under
  those names.
- `test/settings.test.js`: Settings over other apps has the rows, and its text.
- `test/qml-sizes.test.js`: no sheet's text in the launcher has more lines than a sheet draws.
- Preview: `about-github`, `about-report` and `about-acknowledgements` (`tools/native-preview/run.sh`), the
  first two checked for a code on the card (`check-screens.py`).
- Read back once, by hand: each code as the preview draws it, with macOS's own QR reader.

## Not checked without a TV

Whether a phone reads both codes off the panel from where people sit, at the TV's brightness. The report's
code is as dense as the keys page's, which is the one to compare it with there.

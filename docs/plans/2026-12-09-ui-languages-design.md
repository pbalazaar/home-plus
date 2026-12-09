# Home+ in other languages

Approved by the owner in conversation on 2026-12-08 and 2026-12-09:
- the first release has fifteen languages besides English, each a draft until a native speaker has read it:
  a draft is used only by someone who picks it, and a checked language follows the TV's language by itself;
- the English text is the key (`T("Home Button")`), with one JSON file per language in the package, and
  English for any text a file lacks;
- the four parts below: choosing the language, looking a text up and making it fit, the language files and
  what a draft is, testing and release.

The fifteen: German (`de`), Simplified and Traditional Chinese (`zh-Hans`, `zh-Hant`), Spanish (`es`),
Brazilian Portuguese (`pt-BR`), Italian (`it`), Russian (`ru`), Polish (`pl`), French (`fr`), Vietnamese
(`vi`), Dutch (`nl`), Swedish (`sv`), Czech (`cs`), Catalan (`ca`) and Hungarian (`hu`).

## Goal

Someone whose TV is set to one of those languages can read Home+ in it: the launcher, Settings and the
Control Center over other apps, Home+'s toasts, the phone page for keys, and the titles and synopses TMDB
has in that language. Nobody gets, unasked, a translation no speaker of the language has read. A native
speaker can correct a line or check a whole language with a pull request that touches one JSON file.
English looks exactly as it does today.

**Not doing:**
- right-to-left languages: none of the fifteen is one, and the layout isn't mirrored;
- plural rules: a text with a number in it ("%d min left", YouTube's "2 hours ago") is translated in a form
  that's right for any number, an abbreviation where the language has one;
- names and titles that come from elsewhere: apps' names and the titles from Stremio, Jellyfin, Plex and
  YouTube stay as they're given;
- a translation platform: the files are in the repository, and a correction is a pull request or an issue;
- a status per text: draft or checked is said once, for the language;
- shrinking a text to make it fit: a translation that doesn't fit is refused by a check;
- dates and number formats: Home+ shows a clock and no date. The 12-hour clock's AM and PM are two texts;
- the README, the log and errors meant for the log, which stay English.

## What was found

In Home+ 0.27.0 (0fb2215):

- **No language anywhere.** ACCESSIBILITY.md says "Languages: English only". TMDB is asked in `en-US` in
  five places (`tmdb.js`), and for a title's logo in English or in no language.
- **Some 500 texts in three places** (sweeps, not a catalogue: the tool will say). About 320 are the
  launcher's, in some 400 places in `native/src` (most of them in `settings.c` and `setup.c`, some in tables:
  `CATS[]`, `TINTS[]`, `LOOK_NAME[]`). The service has the Control Center's names (about 75, in
  `control.js`), `settings.js`'s copy of Settings' words for the overlay, some 30 on the keys page, its
  toasts, the sign-ins' errors, Default Home's reasons, the update notice and YouTube's "4 min · 2 hours
  ago". The overlay's QML has 33 of its own, the rest of its words coming from the service.
- **The launcher shows some of the service's text as it comes**: the reason after "Couldn't change the
  setting:", a sign-in's error, Default Home's reason, the update notice's title and its two lines, and a
  YouTube video's age, which the service writes with English plurals ("1 hour ago", "2 hours ago").
- **Texts sit in buffers counted in bytes**: 48 for a title in a few places, 64 for About's line about the
  remote, 96 for a line of the Top Shelf's synopsis, 300 for a line of a sheet's text; the update notice
  drops a field that's too long for its buffer. A Cyrillic letter is two bytes and a Chinese character
  three.
- **The fonts.** Inter (Medium, SemiBold, Bold) has Latin, Latin Extended-A, Vietnamese, Cyrillic and Greek
  (read from the files' cmap): every one of the fifteen but Chinese. Other scripts fall back to the TV's own
  fonts, in one weight. The overlay loads the same Inter files (`ControlCenterView.qml`), at sizes
  `test/qml-sizes.test.js` keeps equal to the launcher's.
- **One place cuts a text.** `text_render()` (`gfx.c`) ends a text wider than its place with an ellipsis.
  `text_width()` measures without drawing, and `gfx.c`'s one call outside itself is `r_tex()`, which makes
  the texture: a test can link it with a stand-in for that. Some places have room but no limit (a large
  control's name, the Control Center's editing hints, Close All): a text too long for one runs over what's
  beside it.
- **Lines are broken by hand.** A sheet's text is split at `\n` (`sheet_body()`: each line cut at 900 px, and
  `SHEET_BODY_LINES`, 5, of them drawn). A Settings row's description is one line, 760 px at 24 px: the
  tightest place there is. Only the Top Shelf's synopsis wraps by itself (`wrap_line()` in `shelf.c`, at
  spaces).
- **Rendered texts are kept.** Some twenty text textures are made once: ten in `static` caches (`sheet.c`,
  `draw.c`, `recents.c`, `cc_list.c`), the rest for the whole run (the hints under the dock and the Top
  Shelf, the Control Center's editing hints). A Top Shelf title's texts are kept until its list changes. A
  change of language has to drop them all.
- **The overlay draws with Qt.** Its Settings rows set no width: a name too long for its row runs under the
  value. Its QML loads Inter and nothing else. Its 12-hour clock's AM and PM are Qt's (`Qt.formatTime`); the
  launcher writes its own.
- **A word that's also a value.** A tint is saved by its English name (`iconTint`: "Indigo"), in the
  launcher and in the service.
- **The launcher starts before the service answers.** It draws its first screens (Setting Up Home+, the
  failures) by itself. It keeps no file of its own: it reads the service's `api-token` from the app's folder.
  It asks `/api/status` only until Home+ is set up; after that it listens for the service's events (kept
  3 s for a launcher that isn't listening) and asks again for its data each time it comes back to the front
  (`request_data()`).
- **The TV's language.** LG's developer reference has it in settingsservice: `getSystemSettings
  {"keys": ["localeInfo"]}` answers `localeInfo.locales.UI`, a tag such as `en-US`, and takes `subscribe`.
  The service already asks settingsservice for the store country (`smartServiceCountryCode2`).
- **The package.** `tools/build.mjs` copies `native/assets` whole into the app's folder, which the service
  reads too (`APP_DIR`): files in `native/assets/locales/` reach both with no new build step.
- **Nothing checked that English fits.** Measuring it found four texts wider than their place, cut with an
  ellipsis, and two lines of About's text that a sheet never drew. Both are fixed apart from this (the four
  texts on the branch `fix/about-lines-cut-text`, About's lines in #88), and neither is on main yet.

## Design

### Which language

Settings → General → Language opens a list: Automatic (the default), then each language under its own name
("Deutsch", "Italiano"), a draft marked as one on its row.

**Automatic** follows the TV's menu language. The service reads it when it starts and is told when it
changes. A tag is matched by its language, whatever its region, and Chinese by its script:

| The TV says | Home+ uses |
|---|---|
| `de-AT` | German |
| `pt-PT` | Brazilian Portuguese |
| `zh-TW`, `zh-HK` | Traditional Chinese |
| `zh-CN`, `zh-SG` | Simplified Chinese |
| `nb-NO` (no file) | English |
| a language whose file is a draft | English |

A language picked by hand stays, whatever the TV says, and a draft can be picked.

**The offer.** Once only, when the TV's language is one Home+ has as a draft, Home+ offers it (Use, or Keep
English): as one of the welcome steps on a new install, as a notice after the update on a TV that has Home+
already. Either answer is remembered.

**One place decides.** The service works out the language (the pref `language`: `auto` or a tag) and says
it in `/api/status`, and again whenever the launcher asks for its data on coming back to the front. It also
writes it to a file beside the token file, so the screens the launcher draws when the service doesn't answer
are in the language of last time. A change reaches the launcher as an event (one it misses is made up at its
next return): it drops its kept texts and redraws, without starting again. The overlay is handed its words
each time the service opens it.

**What else follows it.** TMDB's titles and synopses (and a title's logo: in the language, else English,
else none), Home+'s toasts, the phone page for keys.

**When something fails** (the TV's language can't be read, a file is missing or broken): English.

### Looking a text up

- In the launcher, `T("...")` returns the translation, or the English it was given. Names kept in tables
  are translated where they're drawn, not where they're stored. The compiler goes on checking formats
  through it (`format_arg`).
- The service translates everything it sends to be shown: the overlay's Settings pages, the Control
  Center's names, toasts, the errors the launcher shows, the phone page. The overlay looks its own few words
  up in what the service handed it.
- What's stored or compared stays English: a tint is saved by its English name, and shown by its
  translation.
- A sentence is one text with placeholders (`"Sign Out of %s?"`), numbered where a language may need
  another order. An entry whose placeholders aren't the English's is ignored when the file is read, and
  refused by the check.
- One English text with two meanings shares one translation. Where a language needs two, that use gets a
  note in the code and an entry of its own in the files.
- A text with a number has no plural rules. English keeps its two forms as two texts ("%d hour ago",
  "%d hours ago"); a translation uses one form that's right for any number, an abbreviation where the
  language has one.
- A reason that webOS or another service gives stays as it came, after Home+'s own words ("Couldn't change
  the setting: ...").

### Making it fit

- **Paragraphs wrap by themselves** (a sheet's text, a page's): the Top Shelf's wrapper, made to break
  Chinese between characters, with as many lines as the sheet has room for. A `\n` is still a line break, so
  English keeps the breaks it has and draws as before.
- **A one-line place must be fit.** A row's name, its description, a button, a title: the translation has to
  fit the place, and the check refuses one that doesn't. A Settings row gives its name and description the
  width its value leaves, in Home+ and over other apps. A place with room but no limit gets one, so the
  check knows it.
- **Text is never made smaller.**
- **Room in memory.** A buffer that holds a text is sized for the longest translation, and a text that still
  doesn't fit is cut between characters, never inside one.
- **Chinese** is drawn in the TV's own font, in one weight.

### The language files

One file per language, beside the fonts: `native/assets/locales/de.json`. English has none. Settings lists
the files it finds, so a new language is a new file.

```json
{
  "name": "Deutsch",
  "status": "draft",
  "strings": {
    "Sign Out of %s?": "Von %s abmelden?"
  }
}
```

A checked file says `"status": "checked"`, who checked it and at which version of Home+.

A tool (`tools/locales.mjs`) collects every marked text in the launcher, the service and the overlay, and
compares each file with them:

- a text with no translation, or an entry for a text that's gone, is only reported. A missing one shows in
  English, so a pull request that adds English text needn't bring fifteen translations; every file is
  brought up to date before a release;
- placeholders that differ from the English's, a file that isn't valid, or a one-line text that doesn't fit
  its place fail CI.

### Draft and checked

A **draft** has been read by no native speaker. It's listed in Settings marked as a draft, and its page says
so and where to report a wrong line.

A language is **checked** when a native speaker (the owner, for the languages he reads) has gone through
every screen in it, on a TV or in the desktop preview's pictures. The file then names them and the version,
in a one-line pull request the owner merges, and from that release the language follows the TV's.

A checked language stays checked when new text arrives later: the new text's translation shows at once,
unread. The other way, English for new text until someone confirms it, mixes two languages on one screen.

### Wording

Written down in `TRANSLATING.md`, with how to correct a line, check a language or add one:

- LG's own words for LG's things (Home, Settings, Input, Quick Settings), as the TV's menus have them in
  that language;
- Apple's words, and its form of address, for what tvOS has (Control Center, Top Shelf);
- product names left as they are (Home+, Stremio, Homebrew Channel);
- each language's own capitals, not English Title Case.

An issue form for a wrong line joins the three in `.github/ISSUE_TEMPLATE/`.

## Tests

**Does every text fit?**

- As the preview draws the English screens, the launcher notes every text it draws with a width limit: the
  font, the size, the limit and the words. The list is kept in the repository and written again whenever
  the screens are rendered (`tools/test.sh screens`).
- The English screens run fails when any text is cut.
- A check measures each translation against the place its English text was drawn in, with the launcher's
  own arithmetic (`text_width()`). Nothing is rendered, so it runs in CI on every pull request.
- Its limits: a text no scene shows has no known place (the check lists those, and a scene is added for the
  ones that matter); Chinese is measured as one full width a character, since the TV's font isn't in the
  repository; and the Control Center and Settings over other apps are drawn by Qt, which the check doesn't
  run: their words are measured as the launcher draws them, in the same font at the same sizes.

**The rest.**

- The service: which language each tag gives (the table above), a hand-picked language against the TV's, a
  broken or missing file, the offer made once; on every Node the service supports.
- The launcher: `T()`'s lookup and its fallback, entries with the wrong placeholders, wrapping (Chinese, and
  a word longer than a line), under the sanitizers as the other tests are.
- English unchanged: the first pull request's screens compared with main's, scene by scene
  (`tools/native-preview/compare-screens.py`).
- A made-up test language, for the preview only and never in the package: longer, accented copies of the
  English, each in brackets. A text nobody marked stands out in it, its lengths are those of the longest
  languages, and a text cut short by a buffer shows without its closing bracket, which fails the run.
- The preview renders every scene in any language, for looking a language over and for someone checking one
  without a rooted TV.

None of this says whether a translation reads well. That is what checking a language is for.

## Release

Three pull requests, each leaving main fit to release:

1. **Plumbing.** Every text marked, the lookup, the tool, the fit check. English only: nothing on screen
   changes. Its screens run fails on a cut text, so the two fixes above have to be on main first.
2. **Choosing the language.** The TV's setting, Settings → Language, wrapping, Settings over other apps.
   Tried with the test language. With no language file yet, the Language row isn't shown.
3. **The languages.** The fifteen drafts, `TRANSLATING.md`, the issue form, the offer. The README and
   ACCESSIBILITY.md change here.

A language becomes checked in a small pull request of its own.

## Not checked without a TV

- What the C3 answers for `localeInfo`: its shape here is LG's reference's. And whether the subscription
  says when the menu language changes while Home+ runs.
- Which fonts the TV has for Chinese, and how Home+'s screens look in them in one weight.
- Chinese in the Control Center and Settings over other apps: what the compositor's Qt draws for a character
  Inter lacks hasn't been seen.
- What TMDB sends for a title it has no synopsis for in a language (its reference doesn't say): to be seen
  with real titles, in the smaller languages first.
- Other webOS releases (5 to 26): the same two questions, from whoever reports on them.
- What the lookup costs in a frame (`perf:` lines before and after the first pull request).

# Home+ in other languages: the plan

The first of its three pull requests is built (the branch `languages-plumbing`); section 9 says what it did
otherwise than written here. The design is
[2026-12-09-ui-languages-design.md](2026-12-09-ui-languages-design.md), approved by the owner on 2026-12-08
and 2026-12-09. This is how it gets built: where the texts are today, what's added, the steps of each of its
three pull requests, and what each step is checked with.

## Goal

Three pull requests, each leaving main fit to release:

1. **Plumbing.** Every text Home+ shows goes through a lookup, in the launcher, the service and the overlay.
   A tool knows every such text, and a check knows where each is drawn and how wide it may be. No language
   file ships: nothing on screen changes.
2. **Choosing the language.** Automatic follows the TV's language, Settings → General → Language picks one,
   a change shows without a restart, paragraphs wrap, and every one-line place has a limit. Tried with a
   made-up test language: with no real file yet, the Language row isn't shown.
3. **The languages.** The fifteen drafts, `TRANSLATING.md`, the issue form, the one-time offer, the docs.

**Not doing** in these three: what the design leaves out (right-to-left, plural rules, a translation
platform); a list of languages in Settings over other apps (its row opens Home+ on General, as Hidden Apps
does); an English synopsis where TMDB has none in the language (to be looked at with real titles first).

## 1. How the code is laid out today

Read on 0fb2215 (Home+ 0.27.0). The counts are tallies by hand from three read-only sweeps (section 8).

### Where the texts are

| Where | Texts | How they get to the screen |
|---|---|---|
| The launcher, `native/src` | about 320, in some 400 places | Literals handed to helpers that draw at once: `toast()` (46 calls), `sheet_open()` (25), `sheet_add()` and `sheet_add_app()` (52), `sheet_body()` (25), `settings_row()`, `row()` and `settings_desc()` (43), `cc_problem()` (7), and 63 lines that call `text_render()` themselves. Some 45 are `snprintf` formats |
| Its tables | about 50 of those | `CATS[]` and `about[]` (`settings.c`), `TINTS[]`, `LOOK_NAME[]`, `SRC_NAME[]` (`home.h`), `NAME[]` (`cc.c`), the hints in `sheet.c` and `recents.c`, and two macros used as formats: `CONTINUE_HINT` (`home.h`), `PLAYS_HINT` (`shelf.c`) |
| The service, `service/` | about 290, some 125 of them `settings.js`'s copy of the launcher's | `control.js` (about 75: names, groups, values), `settings.js`, `keys.js` (about 30, the phone page), `youtube.js` (about 20), `updates.js` (7), `service.js` (its toasts, and `SETTINGS_APPS`), the sign-ins' errors in `jellyfin.js` and `plex.js`, `ambient.js`, Default Home's six reasons in `default-home.js` |
| The overlay, `native/qml` | 33 | Literals in bindings and in `openSheet()` calls. Two are joined from pieces: `"No room for " + title`, `label + " · " + device` |

By file, in the launcher: `settings.c` 138 places, `setup.c` 52, `actions.c` 29, `shelf.c` 27, `accounts.c` 24,
`home.h` 18, `apps.c`, `cc.c`, `origin.c` and `results.c` 17 each, `updates.c` 12, `main.c` 8, `cc_list.c` and
`recents.c` 5 each, `draw.c` and `input.c` 4 each, `sheet.c` 3. None in `gfx.c`, `render.c`, `net.c`, `luna.c`,
`perf.c`, `idle.c`, `icon.c`, `sound.c`, `tiles.c`, `preview.c` or `util.c`.

Not Home+'s to translate: apps' names (webOS gives them in the TV's language already), titles and synopses
from Stremio, Jellyfin, Plex and YouTube, the names of inputs and of the Wi-Fi, a reason webOS gives.

### Text that crosses between the two

- **Service to launcher, shown as it comes:** the Control Center's names, values, groups and picture modes;
  TV Settings' rows (`SETTINGS_APPS` in `service.js`: Home+'s own words, not LG's); the update notice's title
  and two lines, which `updates.js` keeps as English strings in `view`; a sign-in's `error`;
  `defaultHomeReason`; the reason after "Couldn't change the setting:" and "Couldn't delete it:"; a YouTube
  video's `note` ("4 min · 2 hours ago"), built each time it's asked for, with English plurals
  (`youtube.js:89-103`).
- **Launcher to webOS:** the toast shown over an app it opens (`/api/launch`'s `toast`). `CONTINUE_HINT` is a
  sentence `service.js` has too.
- **Service to overlay:** `state` in the launch parameters (`service.js:811-818`) and the answers of
  `/api/settings`, `/api/control` and `/api/overlay`. After its first answer the panel keeps five things of
  what the opening said, and no more (`run()` in `ControlCenterView.qml`).

### Words that are also values

- A tint's name is what's saved: the launcher posts `{"iconTint":"Indigo"}` (`settings.c:353`) and reads it
  back by comparing names (`results.c:218`); `settings.js` does the same.
- The Control Center's gallery groups its controls by the group's word (`cc_list.c`, and `byGroup` in the
  QML), kept in 24 bytes. A translated word groups the same, but it needs the room.
- Everything else is matched by an id: controls, their kinds and glyphs (`CC_ICONS[]` holds ids, not words),
  looks, sources, home modes, the update's phase, events.

### What's kept once drawn

- `static` textures that are never made again: `draw.c:269` and `:355`, `cc_list.c:202`, `sheet.c:231`
  (three hints), `recents.c:175` and `:187`.
- Made once, at start-up: the hints under the dock and the first Top Shelf heading (`load_assets()`,
  `main.c:245-255`), the Control Center's three editing hints and Reset (`cc.c`), `S.rail_plays` and
  `S.connect_tex[]` (`shelf.c`).
- Made again only when their words change: the Top Shelf's heading and hints (`S.rail_says` is their key), a
  control's name and value (`cc_texts()`), a Top Shelf title's lines (`texts_made`; `shelf_set_details()` is
  how a setting drops them all today).
- A sheet's texts live until it closes. `settings_again()` builds Settings' page again; no other sheet can be
  built again in place.

### Start-up, and how a change reaches the launcher

- Before the service answers, `load_assets()` makes its texts and the set-up screens are drawn
  (`setup_screen()`). The launcher reads one file of the service's, `api-token`, beside its binary
  (`net.c:640-644`; `HOMEPLUS_TOKEN_FILE` in the preview). The service writes it at start and at every
  `/api/status`, since an install replaces the folder (`writeToken()`).
- `/api/status` is asked only until Home+ is set up. Its answer leads straight to `request_data()` and, on a
  first run, to the welcome sheet, before any other answer has come (`setup.c:100-106`).
- After that there's `/api/events` (a long poll; names are found with `strstr`; an event nobody heard is kept
  3 s) and `request_data()` at each return to the front, which asks `/api/prefs` among others. A pref changed
  that way: `clock24`, whose texture is made again once `S.clock_min` is -1.
- `/api/prefs` takes any key and tells nobody (`setPrefs()`).

### How a text is fitted today

`text_render()` cuts a text wider than its limit, with an ellipsis; a limit of 0 is none. One line each,
except where said.

| Place | Font, size | Limit |
|---|---|---|
| A sheet's title | SemiBold 30 | 900 |
| A sheet's text | Medium 26 | 900 a line, split at `\n` only, `SHEET_BODY_LINES` (5) lines |
| A sheet's button, a row's name | Medium 31 | 600, whatever its value takes |
| A row's value | Medium 31 | 380 |
| A row's description | Medium 24 | 760 |
| A page in Settings' list | Medium 29 | 340, in a 400 px pill whose text starts 76 px in |
| A page's title, the line under it | SemiBold 40, Medium 26 | 900, 1000 |
| A toast | Medium 26 | 1300 |
| "Opening ...", under a tile | Medium 26 | 308 |
| The Top Shelf's title, its lines | Bold 66 or two of 56, Medium 26 to 27 | 864; the synopsis wraps (`wrap_line()`, at spaces, 96 bytes a line) |
| The Control Center's problem line | Medium 26 | 424 |
| A row of its lists | Medium 24 | 300 |
| A control's name in the gallery | Medium 20 | 142, two lines, split at a space |
| No limit | | A large control's name, a wide control's name and value (they scroll when focused), the three editing hints, a list's title and value, the gallery's headings, the Top Shelf's heading and hints, the hints under the dock, Recents' hint and Close All |

The overlay is drawn by Qt. Its sheets cut a line at 900 px; its Settings rows set no width at all, so a name
runs under its value; only a page's text wraps (at 1060 px, where the launcher cuts at 900).

### The tests that hold the words

- `test/qml-sizes.test.js`: every name, line and value of `settings.js`'s pages must be a quoted literal in
  the launcher's source (`:105-120`), and so must the overlay's hints and Recents' words;
  `"Picture Mode" : "Inputs"` in both (`:76-77`). Two tests match the shape of a call:
  `text_render(S.f_medium, <size>, CATS[i].name` (`:86`) and the three editing hints (`:147`). No text has a
  straight apostrophe (`:158-164`).
- A dozen or more service tests assert English as the service sends it (`settings.test.js`,
  `control.test.js`, `updates.test.js`, `youtube.test.js`, `keys-page.test.js`, `resume.test.js` and others).
  None sets a language: with none set, every byte has to stay as it is.
- `tools/qml-check/check.qml` asserts seven of the overlay's English texts, and `mock-api.js` answers in
  English.

### The build, the preview and CI

- `native/Makefile`: `SRC` lists the launcher's 27 files and cJSON. `assets/` is copied beside the binary
  only when the binary is built again (`:26-29`). `test:` builds and runs six programs (`:40-48`) and
  `sanitize:` runs them again under ASan and UBSan. None links `gfx.c`, whose one call outside itself is
  `r_tex()`.
- `tools/build.mjs` copies `native/assets` whole into the package, and `tools/check-package.mjs` then
  requires every file it finds there. Nothing under `native/assets` can be for tests only.
- The preview (`tools/native-preview/run.sh`): 76 scenes, each a start of the launcher with its keys, against
  the real service on a stand-in for webOS (`harness.js`, `stub/`). `HOMEPLUS_PREVIEW_PREFS` sets the prefs it
  starts with. Its Docker image has DejaVu and no other font, and Node 18.
- `tools/test.sh` has five sections, fixed. CI: the service's tests on seven legs (the test runner on Node 22,
  the service on the TV's Node), the launcher job (`tools/test.sh native`, then `qml`; 15 minutes at most).
  The screens aren't rendered in CI.
- `test/runtime.test.js` checks every `service/*.js` on the TV's Node and runs again there every test that
  requires one, so a new module and its test need no list.

## 2. Target layout

### New files

| File | What it is | From |
|---|---|---|
| `native/src/lang.h`, `lang.c` | `T()`, `TN()`, reading a language file, the placeholder rule. Without `home.h`, so it links alone in a test | 1 |
| `native/test/lang_test.c` | The lookup, its fallback, entries that are refused | 1 |
| `native/test/text_width.c` | A small program: `gfx.c` with a stand-in for `r_tex()`. Prints the width of each text it's given and, from the second pull request, the lines it wraps to | 1 |
| `native/test/text-places.tsv` | Where each of Home+'s texts is drawn: the font, the size, the limit. Written by the screens run | 1 |
| `service/lang.js` | `tr()`, `tn()`, reading the files, the placeholder rule, the overlay's texts; from the second, which language the TV's tag gives | 1 |
| `test/lang.test.js` | Runs on every Node the service supports | 1 |
| `test/fixtures/placeholders.json` | Pairs of texts the rule takes or refuses: one list for the launcher's rule and the service's | 1 |
| `tools/locales.mjs` | `collect`, `check`, `places`, `pseudo` | 1 |
| `test/locales.test.js` | The tool's own tests, and that the repository passes its check | 1 |
| `native/assets/locales/<tag>.json` | The languages | 3 |
| `TRANSLATING.md`, `.github/ISSUE_TEMPLATE/translation.yml` | | 3 |

### Names

- The launcher: `T("Home Button")` looks a text up. `TN("Remote")` only marks one that sits in a table or a
  macro, and it's looked up where it's drawn: `T(CATS[i].name)`.
- The service: `tr('Home Button')` and `tn('Picture Mode')`. Not `t`: several functions there have a local
  `t`. With arguments it fills the placeholders: `tr('“%s” is in %s’s Continue Watching', name, app)`.
- The overlay: `view.tr("Settings")`.
- A sentence is one text. A placeholder holds only a name or a number that comes from elsewhere (an app, a
  title, a version). One of Home+'s own words inside a sentence makes that sentence a text of its own.

### What the service says, and where

- `language` in config.json, beside `homeMode`: `auto` (or nothing), or a tag. Not among the prefs, so
  `/api/prefs` can't set it.
- A file `language` beside `api-token`, holding the tag in use (`en` for English), written the way the token
  is and when it is, and whenever the language changes. `HOMEPLUS_LANGUAGE_FILE` stands in for it in the
  preview and the tests.
- The language files: `<app's folder>/assets/locales/`, or `HOMEPLUS_LOCALES_DIR`.
- From the second pull request: `language` in `/api/status`; `GET /api/language` (the language in use, the
  choice, the TV's tag, the files found: tag, name, status) and `POST /api/language {"language": ...}`, which
  takes `auto` or a tag it has a file for; the event `language`.
- The overlay's own words in its launch parameters, as `words` beside `state` (not in it: `run()` replaces
  `state`). Only the texts its QML has, which the service reads from the QML files when it starts.

## 3. Steps

### Before the first pull request

- **On main first:** the four cut texts (16b4258 on the branch `fix/about-lines-cut-text`, not pushed) and
  About's lines (#88, open). The first pull request makes the English screens run fail on a cut text, and
  main has both.
- **Each pull request** is a branch in a worktree, cut from a fresh `origin/main`, pushed and opened as a
  pull request, merged by the owner. #88 touches `settings.c`, `sheet.c`, `actions.c`, `service/settings.js`
  and `test/qml-sizes.test.js`, all of which the first pull request marks: whichever lands second is rebased.
- **Two looks at the TV**, read-only, needed before the second pull request is done (over `ssh -tt`:
  `luna-send` prints nothing without a terminal):
  `luna-send -n 1 luna://com.webos.settingsservice/getSystemSettings '{"keys":["localeInfo"]}'` and
  `ls -la /usr/share/fonts`.

### Pull request 1: plumbing

Each step builds and passes on its own.

1. **`lang.c`.** `const char *T(const char *english)`, declared `format_arg(1)` so the compiler goes on
   checking a format's arguments against the English. With no table it returns what it's given.
   `lang_load(path)` reads a file with cJSON (already in `SRC`), keeps its entries sorted by key and looks one
   up with `bsearch`. It takes no file over 512 KB, and skips an entry that's empty, over 2,000 bytes, or
   whose placeholders aren't its key's: the same conversions in the same order, or all of them numbered
   (`%1$s`) with every number used. `lang_test.c` and the Makefile's `test:`; `lang.c` joins `SRC` and
   AGENTS.md's list of files without `home.h`.
2. **`service/lang.js`**, for Node 8.12: `tr()`, `tn()`, `read(file)` under the same limits, the same
   placeholder rule, `use(tag)`, `languages()`. It keeps one language's texts in memory, and of the others
   their name and status. `test/lang.test.js` and the shared fixture.
3. **`tools/locales.mjs`**, for Node 18 (the preview image's) and 22. `collect` reads the texts out of the
   sources: in C every string literal inside a `T(...)` or `TN(...)`, adjacent literals joined and escapes
   decoded (`"\xE2\x80\x99" "s"`, `\n`), so a choice between two literals gives both; in the service the
   first argument of `tr()` and `tn()`; in the QML the literals inside `tr(...)`, with the function
   `service/lang.js` uses for the overlay's words. `check` passes every language file through
   `lang.js`'s `read()`, reports texts without a translation and entries for texts that are gone, and fails
   on an invalid file, wrong placeholders, a `\n` the English doesn't have, or a bare literal handed to one of
   the launcher's text helpers. `test/locales.test.js`.
4. **Mark the launcher's texts**, a file at a time, `home.h`'s tables first, then `settings.c`, `setup.c` and
   the rest by size:
   - a literal becomes `T("...")`; a choice of two, `T(x ? "On" : "Off")`;
   - a table's entry or a macro becomes `TN("...")`, with `T()` where it's drawn. A tint's row shows
     `T(TINTS[i].name)`; `settings.c:353` still posts `TINTS[i].name`;
   - a format: `snprintf(msg, sizeof msg, T("Sign Out of %s?"), who)`;
   - sentences made of pieces become whole ones. The Top Shelf's heading: "Continue Watching",
     "Continue Watching · %s", "Continue Watching · %s · %s". `rail_fill()` takes its two hints finished, in
     place of `opens`: "OK opens %s", "OK opens this title in %s", "OK opens this video in %s", and the three
     that start "Left and right for more". The one top hint names the Control Center in its own sentence.
     "%d min left" is a text, and the dot before it is joined on after.
   After each file: build, `make -C native test`, and the scenes that file draws compared with main's.
5. **Mark the service's texts.** `control.js`: names, groups and values through `tr()` in `state()`, its
   tables marked `tn()`. `settings.js`: every name, line and value; a tint's row shows `tr(name)` and saves
   the English. `service.js`: its toasts, `SETTINGS_APPS`' labels. `updates.js`: its three texts made when
   they're asked for, from the phase and the versions it keeps, not kept as strings. `keys.js`: each sentence
   a text, its links put in as placeholders, every translation escaped as any other text is. `youtube.js`:
   "%d minute ago" and "%d minutes ago" and the rest as whole texts. The sign-ins' errors, `ambient.js`,
   Default Home's reasons (`tn()` where they're thrown, `tr()` where they're sent to be shown). Logs, errors
   meant for the log and what luna answers stay as they are.
6. **The overlay.** `view.tr()` around its 33 texts; the two joined ones become "No room for %s" (the
   launcher's text too) and a plain join of two names. `ControlCenter.qml` keeps `words` from its launch
   parameters. Its 12-hour clock writes its own AM and PM, as the launcher does. The service reads the QML's
   texts at start (and again when `overlayMain()` finds the QML changed) and sends their translations as
   `words` when a language is in use. A case in `tools/qml-check/check.qml`: launched with `words`, the panel
   says them.
7. **The tests that match a call's shape** (`qml-sizes.test.js:86` and `:147`) take the `T(`. The others
   hold as they are: a marked literal is still a quoted literal.
8. **The language at start.** The service: `language` in config.json names a file it can read, or it's
   English; it writes `language` beside the token. The launcher: before `load_assets()` makes its first text,
   it reads that file (a tag: at most 15 letters, digits and hyphens) and loads
   `assets/locales/<tag>.json`. Nothing writes `language` into config.json yet, and no file ships: on a TV
   this reads `en` and loads nothing.
9. **The test language.** `tools/locales.mjs pseudo <folder>` writes `qps.json`: each text in brackets, its
   vowels accented, a third longer, its placeholders and `\n` as they were. `HOMEPLUS_PREVIEW_LANGUAGE=qps`
   has `run.sh` make it in a temporary folder, point the launcher and the service at it
   (`HOMEPLUS_LOCALES_DIR`), have the harness start with it in config.json, and refuse to write into
   `preview/`, where the English pictures are kept.
10. **The places.** `Font` keeps its file's name, and `text_render()` called with a limit adds a line to the
    file `HOMEPLUS_TEXT_PLACES` names (the font, the size, the limit, whether it cut, the words). `run.sh`
    sets it for every scene. At the end of a whole English run, `tools/locales.mjs places` keeps the lines
    whose words are one of Home+'s texts (as they are, or a format filled in), writes
    `native/test/text-places.tsv`, and fails on any that was cut.
11. **The fit check.** `native/test/text_width.c`, built by `make test` and run there once, which puts
    `gfx.c`'s layout under the sanitizers for the first time. `tools/locales.mjs check --width <program>`
    measures each translation in each place its English is drawn in: the same arguments in its placeholders,
    an argument that's one of Home+'s texts translated too, a Chinese character counted as one full width.
    `tools/test.sh native` runs it after the C tests, so it runs in CI's launcher job. With no language file
    it has nothing to refuse: `test/locales.test.js` tries its arithmetic on a made-up file.
12. **Docs.** CONTRIBUTING.md (the pieces; a new text goes through `T()`, `tr()` or `view.tr()`; the tool and
    the test language under Testing), CLAUDE.md (the pieces, the new environment names), AGENTS.md.

### Pull request 2: choosing the language

1. **Which language a tag gives** (`lang.js`): the design's table, as tests. The language whatever the
   region; `zh-TW`, `zh-HK`, `zh-MO` and any `zh-Hant` are Traditional, other Chinese Simplified; a language
   with no file, or whose file is a draft, is English under Automatic; one picked by hand stays.
2. **The TV's language.** `watchLanguage()` beside `watchForeground()`, with its retries (3 s after a cancel,
   10 s after an exception): a subscription to `getSystemSettings {"keys":["localeInfo"]}`. A refusal is
   logged once and means English. In the harness, `HOMEPLUS_PREVIEW_TV_LANGUAGE` is `tv.localeInfo`, and the
   stub's `subscribe()` answers it once when no script is given.
3. **Saying it.** `language` in `/api/status`; `GET` and `POST /api/language`; the event `language`; the
   file beside the token written again. On a change `tmdb.js` forgets what it kept, its genre lists too
   (`setRegion()` leaves those), asks in the new language in its five places, and takes a title's logo in the
   language, else English, else none. The Top Shelf is asked for again (`featured`).
4. **The launcher takes a change.** `on_status()` uses the answer's `language` before `request_data()` and
   the welcome sheet. `request_data()` asks `/api/language`, and the event `language` asks it again.
   `lang_use(tag)` loads the file and drops what's kept: the six `static` caches check a count that
   `lang_load()` raises; `load_assets()`' texts and the Control Center's hints are made again by a function
   of their own; `S.rail_says` and each control's kept name are cleared; the Top Shelf's lines go as
   `shelf_set_details()` drops them; the clock is drawn again; a toast is dropped. Settings, the set-up
   screen and the welcome steps are built again in place, and any other open sheet is closed. Then it asks
   again for what the service words: `/api/control`, `/api/system`, `/api/home`, `/api/updates`.
5. **Settings → General → Language**, shown when there's at least one file. In Home+: a row with the
   language's own name, or Automatic and what that gives; OK opens the list (Automatic, then each language
   under its own name, a draft marked as one, a tick on the one in use), and picking one posts it. Over other
   apps: the row opens Home+ on General.
6. **Wrapping.** `wrap_line()` moves to `gfx.c` as `text_wrap()`, taking its width, and breaks Chinese
   between characters (never before closing punctuation). `sheet_body()` wraps each `\n` paragraph at 900 px,
   up to 8 lines where the sheet has the room. The overlay's sheets and pages wrap at 900 too.
7. **Limits.** A row's name and description get the width its value leaves, in `sheet.c` and in
   `SettingsPanel.qml` (which gets widths and an ellipsis). Then each place in section 1's last row gets a
   limit English fits, and the page names in Settings' list the room the pill really has.
8. **Room in memory.** One `text_fmt()` in place of `snprintf` where a text is made: it never ends inside a
   character. The buffers that hold a text are sized for three bytes a character (48 for a title, 24 for a
   group, 64 and 96 for hints, the update notice's 160 and 400).
9. **The check learns wrapped places.** A wrapped paragraph is noted with its width and the lines it may
   take; `text_width.c` wraps with `text_wrap()`; `check` refuses a translation that needs more lines.
10. **The test language is a gate.** A whole run in it: no text without its closing bracket (a buffer cut
    it), and the places it doesn't fit are listed, each then widened, wrapped, or left with a line saying a
    translation there must be short.
11. **Scenes**: the Language list, and a few in the test language (the home screen, a Settings page, a
    wrapped sheet, the Control Center). `docs/ARCHITECTURE.md` gets `/api/language`.

To try it on a TV, the test language's file is copied by hand into the app's `assets/locales/`: the row
appears, and the language can be picked and dropped again.

### Pull request 3: the languages

1. **The build.** The Makefile copies `assets/` by a rule of its own, so a changed language file reaches the
   preview without a `.c` file changing. The preview image and CI's launcher job get a font with Chinese
   (Debian's `fonts-droid-fallback`, once it's checked that it lands where `gfx.c` looks).
2. **The words first.** For each language, LG's words for Home, Settings, Input and Quick Settings, and
   Apple's for the Control Center and the Top Shelf: a table in `TRANSLATING.md`. LG's are in the TV's own
   resource files (a third read-only look, to ask for); Apple's in its tvOS user guide in each language.
3. **The fifteen files**, each through `check` until nothing is missing and everything fits. A file says
   which tag TMDB is asked in (`"tmdb": "de-DE"`, `"zh-TW"`).
4. **The offer.** The service says when the TV's language is a draft that hasn't been offered
   (`languageOffered` in config.json). The launcher asks once: a welcome step after the first on a new
   install, a notice on a TV that has Home+ already. Use posts the language; Keep English posts that it was
   offered.
5. **A draft says it's one**: a line on the Language list while a draft is in use, with where to report a
   wrong line, and its QR code if #88's are on main.
6. **Pictures.** Every scene in every language (`HOMEPLUS_PREVIEW_LANGUAGE=<tag>`, about 6 minutes each),
   looked over for a cut, an overlap or a wrong font. Not kept in the repository.
7. **Docs.** `TRANSLATING.md` (the wording rules, how to correct a line, check a language, add one), the
   issue form, CONTRIBUTING.md, the README (a Languages section; General's line in the Settings table),
   ACCESSIBILITY.md's "English only", CLAUDE.md.

A language becomes checked in a pull request of its own: its file's status, who read it, at which version.

## 4. Checks for every step

- The launcher builds for the desktop, and `tools/test.sh native` passes: the C tests, the same under ASan
  and UBSan, the fit check.
- `node --test test/*.test.js` passes on the Mac's Node 22, and again with `HOMEPLUS_SERVICE_NODE` set to an
  old Node, since `lang.js` and its test run on the TV's.
- `tools/test.sh qml` passes.
- `tools/test.sh screens`, then `tools/native-preview/compare-screens.py` against main's pictures. In the
  first pull request every scene is "the same". In the second, every scene but the new ones.
- A run in the test language, looked at: in the first pull request for a text nobody marked (it has no
  brackets), in the second as step 10 says.
- `tools/test.sh package`.
- On the TV, by the owner: each pull request's build, and `perf:` lines before and after the first (a
  return to the front, a Settings page, the Top Shelf turning).

## 5. Risks

- **The first pull request is wide**: some 700 texts marked in about 30 files. It's mechanical, and what
  guards it is pixels (every scene the same), the tests that hold the words, and the test language.
- **A text left unmarked** stays English on a translated screen. The check catches a bare literal handed to
  a text helper; the test language shows the rest, in the scenes there are.
- **Three readers of one rule.** The launcher and the service each refuse wrong placeholders, and the tool
  uses the service's. One fixture keeps the C and the JS in step.
- **A language file is someone else's text.** It's escaped on the phone page, its placeholders are checked
  before a format ever sees it, and its size and each entry's are capped where it's read.
- **Qt isn't measured.** The overlay's texts are checked at the launcher's widths. Qt may lay a line out a
  few pixels wider and wrap it a word sooner: to be seen in pictures of the panel, which the check can't make.
- **The overlay's opening** carries its words (about 3 KB more). Its time on the C3 is the service's log
  from the launch to the panel's `opened`: read before and after.
- **Start-up.** The launcher reads and parses some 30 KB before its first frame. `perf: back` and the first
  start say what that costs.
- **The places list** is written by a run of the scenes. A text that one run draws and the next doesn't
  would change the file each time: none is known, and one that turns up gets a fixed scene.
- **#88** changes what a sheet's lines are (a test of its own counts them against `SHEET_BODY_LINES`). The
  second pull request's wrapping changes that count's meaning, and takes the test with it.
- **Chinese**: which font the TV draws it in isn't known, nor what Qt does in the overlay. Both are looked at
  before the two Chinese files go in; if either is bad, they wait and the other thirteen go.
- **`language` beside the token** goes the way the token goes at an install and at an uninstall.

## 6. What the design left open, decided here

- The names: `T()` and `TN()`, `tr()` and `tn()`, `view.tr()`.
- `language` in config.json isn't one of the prefs, and has its own `/api/language`, which checks it.
- The file beside the token is `language`, holding a tag.
- The first pull request already reads a language at start, so the preview can show the test language.
  Nothing on a TV can set one until the second.
- The overlay gets only its own words, which the service finds in its QML.
- Over other apps the Language row opens Home+: that Settings has no list to pick from.
- A sheet's text may take 8 lines.
- A language file names TMDB's tag for it.
- A placeholder is only for a name or a number from elsewhere, so a few sentences built from pieces today
  become several whole texts.
- The checks ride in what's there: the files' validity in the service's tests, the fit in
  `tools/test.sh native`. No sixth section.

## 7. Later, not in these three

- English for a synopsis TMDB lacks in the language.
- The phone page in the phone's language, not the TV's.
- Picking a language over other apps.
- Right-to-left languages, plural rules, a second weight for Chinese.

The rest of what was asked for with this, other webOS releases and what Luma's home screen has, each gets a
design of its own.

## 8. What was checked

- Three read-only sweeps of 0fb2215 on 2026-12-09: the launcher's texts, helpers, tables, kept textures and
  limits; the service's texts and how each reaches a screen; the overlay, the preview, the tools and CI. The
  counts in section 1 and its table of limits are theirs, tallied by hand.
- Read again for this plan, line by line: `gfx.c`'s outside calls, `text_width()` and `text_render()`, the
  Makefile, `load_assets()`, `on_status()`'s end, the tint's two lines, the `static` caches, `wrap_line()`,
  `shelf_set_details()`, `rail_fill()` and its callers, `sheet_body()`, Settings' General page;
  `writeToken()`, `/api/status`, `setPrefs()`, `openOverlay()`'s parameters, `SETTINGS_APPS`, `updates.js`'s
  texts, `youtube.js`'s note, `settings.js`'s General, `tmdb.js`'s logo and `setRegion()`, `keys.js`'s page;
  `run()` in the QML; the copy tests; the stub and the harness's TV settings; `run.sh`; `tools/test.sh`.
- The preview image's fonts and Node, listed from the image itself.
- TMDB's reference: `language` is a language and a country (`en-US`), and `include_image_language` a list
  that may hold `null`. It doesn't say what comes back for a title with no translation.
- Not done: no code, no build and no test for this plan. Nothing was asked of the TV. The line numbers are
  0fb2215's and will move.

## 9. The first pull request, as built

It did what section 3 says, on 58d4527 (which has #88), with the four cut texts' fix as its first commit.
What differs:

- **The count.** 481 texts, not some 700: 317 in the launcher, 291 in the service, 35 in the overlay (33 were
  counted), many of them in two of the three.
- **A choice is marked literal by literal** (`on ? T("On") : T("Off")`): that's what `collect` reads.
- **The Top Shelf's heading** is `T("Continue Watching")` joined to the apps' names with a dot, in any
  language, not three texts.
- **`rail_fill()`** takes the app and which of three hints it is (`OPENS_APP`, `OPENS_TITLE`, `OPENS_VIDEO`),
  and makes the hint itself.
- **An error the screen says** is thrown with `problem()`, whose message stays English for the log, and sent
  with `shown(e)`. `tn()` and `tr()` alone couldn't carry a name or a number.
- **`updates.js`** keeps its texts in English and says them in `state()`. **`keys.js`**: a link's words are a
  text of their own, put into their sentence's placeholder. **`settings.js`** asks the TV for TV Settings'
  names again when the language isn't the one they were asked in.
- **The overlay's words** are read out of its QML only when a language is in use. Its clock's function is
  `clockText()`: an item there has `id: clock`, which hides a function of that name.
- **A translation may have no more lines than its English**, and no "%%" where the English has no "%":
  `check` refuses both.
- **Wi-Fi is a text**, not a name: German menus say WLAN.
- **The language file** is written at start and at each `/api/status` by `writeForLauncher()`, which writes
  the token too. `auto` is English until the second pull request. A `language` file in a package fails
  `tools/check-package.mjs`.
- **Buffers** that were close to their English were enlarged here, not left to the second pull request's
  `text_fmt()`, and so were those that keep what the service names.
- **The places file** holds the words as drawn, not which text they are: `check --width` works that out
  again, so the file can be read. A version in a text is written `0.0.0`. `places` writes nothing while an
  English text is cut. `make test` draws every line of the file, under the sanitizers too.
- **What the places don't cover.** 242 places, and 139 of the launcher's 317 texts in none
  (`check --width <program> --unplaced` lists them): hints and the Control Center's names, drawn without a
  limit (the second pull request's step 7); the gallery's two-line names, which the launcher wraps (its
  step 9); "Movie", "Season %d", "%d min left" and the like, joined into one line of a title's details;
  toasts and failures no scene shows. Every toast is drawn in one place (Medium 26, 1,300 px), every colour
  where Blue is: the check could be told so, if it turns out to matter.
- **Two scenes differ between two runs of one build**: `back-focus` (taken 10 ms after the return) and
  `first-run-add-keys` (its QR code's link is random). Every other scene is what it was on 58d4527.
- **Seen in the test language, for the second pull request**: a row's description runs under its value; the
  Control Center's names fade out at their tile's edge with no ellipsis; its editing hint is wider than the
  panel; `shelf.c`'s synopsis is wrapped by bytes into `char line[96]`.
- **Not done**: nothing was tried on a TV, and the two looks at it (section 3) are still to ask for.

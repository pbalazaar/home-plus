# Home+ — notes for Claude

tvOS-style launcher for a rooted LG C3 (webOS 9.2.1, firmware 23.20.59, kernel aarch64, **32-bit ARM userland**,
SDL2 2.0.14, GLES2/EGL/Wayland). The TV: `<tv-ip>`, root SSH via Homebrew Channel
(`ssh root@<tv-ip>`, or an alias of your own).
PicCap and HyperHDR run on the TV, so keep GPU/CPU use low.

## Pieces
- One package, `com.github.pbalazaar.homeplus` (launcher, service, boot script). The old
  `com.atvlauncher.*` ids are gone; the service still skips them in app lists. So is
  `com.github.pmiraka.homeplus`, Home+'s id up to 0.14.0 (`OLD_ID`): a new id is another app, whose
  service would take the port, so it's uninstalled first (`tools/install.sh` does it; the launcher's
  "Uninstall the Old Home+" says so when `/api/status` isn't its own service's), and LG Input Hook
  binds made for it count as Home+'s.
- `service/` — the webOS service `com.github.pbalazaar.homeplus.service`: a native program in C (`service/src/`; it was
  JavaScript on the TV's own Node until 0.31.1), elevated with Homebrew Channel's `elevateService` (the launcher asks;
  see First run). Luna methods + a local HTTP API on `127.0.0.1:47823` (see `docs/ARCHITECTURE.md`). How it's built is
  in "The service's C" below; the file names here are its `service/src/` unless they say otherwise.
  Also: Home button takeover (`watch` mode, and `redirect` = No Flash: a bind mount over LG home's
  start page, approved by the owner, or where that can't work (the C3) Home+'s key filter in LG's compositor,
  `keyfilter.c`, with `reload_guard.c` for the Quick Settings a change to the filters' list can bring up, see
  Known TV quirks; and an app that quits brings Home+ at once, see Known TV quirks), settings
  apps, recents, and Continue Watching from
  Stremio + Trakt (`stremio.c`, `trakt.c`; OK on a card opens it in Stremio Origin by its launch link, and Play
  From Beginning plays it there once they're paired, `stremio_origin.c` and the launcher's `origin.c`, see Known TV
  quirks), Jellyfin (`jellyfin.c`), Emby (`emby.c`; what the two do the same is `media_server.c`) and Plex
  (`plex.c`), and what's popular
  on streaming apps from TMDB (`tmdb.c`, key via `tmdbSetup`), or an app's own recommendations from LG's
  `getAllContents` (`recommendations.c`; hold OK on the app, Hide Recommendations: prefs
  `hiddenRecommendations`, its ids, and TMDB's are shown instead), or, signed in, new videos from the owner's
  YouTube subscriptions in YouTube's (`youtube.c`, see Known TV quirks). The launcher shows each as a Top Shelf
  carousel (one title at a time, turning every 10 s unless Settings keeps it still; Up then Left/Right steps through).
  The Control Center (`control.c`, `/api/control`, luna `control`) uses tvpower (`power/powerOff`,
  `power/turnOffScreen` with `standbyMode: "active"`: "passive" can't bring the picture back), settingsservice
  (sound output, picture mode, and steppers over any described setting), tvReservationAgent (the sleep timer)
  and eim (inputs). Its controls are a catalogue in `control.c` plus `ambient.c` (HyperHDR's LEDs over its
  JSON-RPC on 127.0.0.1:8090, PicCap's capture over its luna service); the list on show is `controlCenter`
  in config.json (editable from the launcher: hold OK in the Control Center). Sign-ins
  are codes/QR codes approved on another device (Stremio's link.stremio.com, Jellyfin Quick Connect,
  Plex's PIN at plex.tv/link, Google's code at google.com/device), but Emby's, which has none: a user name and a
  password typed on a phone (First run, the keys page). `tools/native-preview/harness.js` mocks the first three and Emby
  (`HOMEPLUS_PREVIEW_MEDIA`; Emby's app is there only with `HOMEPLUS_PREVIEW_EMBY`), TMDB (`HOMEPLUS_PREVIEW_TMDB`), Trakt's
  sign-in (`HOMEPLUS_PREVIEW_TRAKT`, on 47905: nobody enters its code, which runs out after 2 s) and Google
  (`HOMEPLUS_PREVIEW_YOUTUBE`, on 47903: 47902 is the stand-in HyperHDR's). LG's generic backgrounds (`*default_background*`, `*_preview.png`)
  don't count as artwork: those apps get the icon glow.
  Logs to `/tmp/homeplus-service.log` (the native app logs there too, via `POST /api/log`; the start before's is
  `.1`). What each start-up of the TV did, across restarts: `/var/lib/webosbrew/homeplus-boots.log`
  (`boot_history.c`; the boot script adds its own lines), which tells a start-up whose boot script
  Homebrew Channel skipped (its failsafe mode, see Known TV quirks): not before the history has a line of the
  boot script's (a Home+ from before it wrote none), nor in a start-up Home+ was installed or updated in (the
  script's ctime is after the start-up began). That the script ran in this start-up is told by the folder it makes
  in /tmp (`homeplus-boot-script`), not by the boot id in the lines: the C3 starts from a saved image (`snapshot`
  and `resume=` on its kernel's command line), so its `boot_id` was the same in all 33 start-ups from 2026-12-11
  to 12-22, and up to 0.31.1 a skipped one couldn't be told there. "Home+ in front" is the first time it is within two
  minutes of the boot script's `startup`, whoever opened it (`starting()`, `home.c`): a start-up's time, with no stopwatch.
- `native/qml/` — the Control Center over other apps: QML that LG's compositor (surface-manager) runs as a
  system UI, as it runs LG's Quick Settings, opened by the service on the Settings key when Home+ isn't in
  front (`systemUIManager/launch` with our own `main` and `windowType: _WEBOS_SYSTEM_UI_TYPE_OVERLAY`; the
  video keeps playing). `ControlCenter.qml` is the window (lifecycle, the API calls), `ControlCenterView.qml`
  the panel (Home+'s sizes, editing, lists, gallery, sheets), `SettingsPanel.qml` Settings' two panes (with
  `Reduce Motion` and `Reduce Transparency` kept in-place under Accessibility so they can toggle over playing
  video, alongside the six section handoffs to Home+) and
  `RecentsStrip.qml` Recents, over the video too (made the first time they're wanted; if one can't be, its tile
  opens Home+ as before), `service/src/settings.c` the pages they draw (the launcher's words: `test/qml-sizes.test.js`
  compares them; what needs Home+'s own screen, like a sign-in's QR code, opens it on that page), `Glass.qml` its glass, `Tint.qml` a glyph's
  colour, `Marquee.qml` a long name; `glyphs/` are Home+'s procedural SDF icons from `gfx.c` as PNGs (`tools/make-glyphs.sh`), `sounds/` its
  focus sounds (`tools/make-sounds.py`). Found on the C3:
  - The compositor keeps every QML file it has loaded, by URL, until the TV restarts: the service opens it
    from a link named for the files' time (`qml-<time> -> qml` in the app folder), so updates load.
  - It may call only `com.lge.*`, `com.palm.*` and `com.webos.*` over luna ("Not permitted to send to"
    ours), but `XMLHttpRequest` to `127.0.0.1` works: the panel uses the API, the token is in the launch params.
  - Back closes an overlay unless its window sets `_WEBOS_ACCESS_POLICY_KEYS_BACK` "true" (as LG's Quick
    Settings do); then Back arrives as key `0x1200003`. OK is `Qt.Key_Return`, a press and a release (no repeat).
  - Its glass: `com.webos.service.capture/executeOneShot` `method: VIDEO` (the video, without any graphics)
    takes ~350 ms a frame at any size, so ~3 a second; DRM'd video gives none.
  - The service (`service/src/overlay.c`) takes one capture at a time (`96×54` PNGs, the snapshot too, and the next
    opening's), up to 10 a second from each start (paced by the TV's own capture speed); a frame the same as the
    one on show isn't sent, one that stays the same is looked at less and less often (`still_wait()`: once a second after
    a dozen, every frame again from the first change), and with no picture it tries less often (to 5 s).
  - The panel opens with the last state the Control Center had (`control_last()`), without waiting for the TV, which is
    asked at the same time: its answer is the one to the panel's `opened`, and `fresh()` puts in what changed. The log
    says how long each opening took ("on screen N ms after the key").
  - Glass and what lies on it are one pass where they can be: `Glass.qml` draws the colour over it (`veil`) and its rim
    itself, `plate` (`ControlCenterView.qml`) is two layers' colours worked out as one, the corner's shade is drawn at an
    eighth of its size, and Settings' rows stay from page to page (`made`, `SettingsPanel.qml`). A layer of one's own over the
    whole panel costs more than all its text.
  - The C3 has one video capture (the media resource `VT_CAPTURE`, `com.webos.media/getActivePipelines`
    shows who holds it), and PicCap's vtcapture keeps it while it captures (after a reboot, from boot): then
    VIDEO says `ERROR_NOT_INITIALIZED`, and DISPLAY, screenshots included, is black where the video is. The
    service checks each frame (`service/src/png.c`): black behind the panel isn't shown, and the glass is clear.
    Settings → Control Center → Blur Over Video (`ccBlurVideo` in prefs, with PicCap): pauses PicCap's capture
    while it's open (`ambient.c`). The glass has no Light/Dark: like tvOS's, it takes its look from what's behind.
  - It can't post a notification that leaves the remote to the app: an overlay keeps the keys even when it
    doesn't take them (tried), so Home+'s hints stay LG's toasts.
  - Sounds play through QtMultimedia's `SoundEffect` (`Sounds.qml`, loaded on its own in case it can't), which
    can't pan: they play in the middle. `tools/make-sounds.py` writes them from `sound.c`'s numbers, and
    `native/test/sound_test.c` fails if the two differ.
  - In a Repeater's delegate, a name is looked up on the delegate's own item before the file's ids, so an id
    such as `right` or a property such as `top` is an anchor line there (a width of undefined, and no error):
    `tools/qml-check` only drives the logic, so render a panel too when its layout changes.
  - An `id` hides a function of the same name in its file ("Property 'clock' of object [null] is not a
    function"): the view's clock text is `clockText()`, beside an item with `id: clock`.
  - Never take a row out of a ListModel while the list is telling its delegates of a change (from a role's `on...Changed`,
    or an animation of no length started there): Qt goes on to read the row it has just freed, and now and then crashes,
    in LG's compositor on a TV (`takeAway()`, `RecentsStrip.qml`). `tools/qml-check/freed.qml` closes those cards with
    freed memory overwritten (`run.sh`), where the mistake crashes every time.
  - No logs: to debug, put a `Text` on screen and take a screenshot. `touch /tmp/homeplus-cc-fps` shows its
    frame rate and the last key code. A failure to load is reported to the service (`overlay failed:` in its log).
- `native/panel/` — the same over other apps on webOS 26, where that compositor is gone: a web page in a small app's window
  (see Known TV quirks, webOS 26).
- `native/` — the launcher (`com.github.pbalazaar.homeplus`): C, SDL2 + our own GLES2 renderer
  (`src/render.c`: Liquid Glass shader, SDF shapes, Kawase blur; GL loaded at run time),
  `src/sound.c` (focus sounds made at the first quiet moment, in stereo: deeper on big items, softer on quick moves, panned
  with the focus, each mixed into what's still playing; `docs/plans/2026-11-28-focus-sounds-design.md`).
  The launcher itself is a file per feature (`src/home.h` lists them, with the layout, types and the one
  global state `S` they share): OLED idle stages and pixel orbit are in
  `main.c`'s `update()`, the wait for the next stage in `idle.c`. Guided setup, the 60-second Home button check,
  **Learn Your Remote** and preset previews live in `src/design.c` (its unbranded remote art, `mr23-home.png` and
  `mr23-guide.png`, is generated reproducibly from `gfx.c` glyphs and Inter by `tools/make-remote-art.py`).
  Accessibility presets, per-section controls and optional spoken guidance (`POST /api/speak`, 150 ms trailing
  debounce so focus settles before TTS speaks) live in `src/access.c`. On webOS (verified on the C3),
  `com.webos.service.tts/speak` runs locally offline and is gated by LG's `option.audioGuidance` setting
  (returning `8101` `"Audio Guidance is off"` when off): the service subscribes to
  `settingsservice/getSystemSettings` for `option.audioGuidance` so Home+ mirrors it automatically (emitting
  `prefs` on `/api/events`), and toggling **Spoken guidance** in Home+ updates `option.audioGuidance` via
  `setSystemSettings` (reverting it if TTS still fails).
  Large Text (`S.large_text`: 0, 1 Large, 2 Extra Large) also grows the Control Center's words, its lists', Recents'
  and a toast's, by the steps the overlay takes (`CC_BIG`, `HINT_BIG`, `LIST_BIG` in `home.h`; `test/qml-sizes.test.js`
  holds the two to the same steps): a pill's name too long for it then scrolls while it has the focus, as over other
  apps. `HOMEPLUS_PREVIEW_SCENE=large-text` renders those, and Recents with On-screen tips off.
  Frame timing (`perf.c`), off unless `/tmp/homeplus-perf` exists in Home+'s jail
  (`/var/palm/jail/com.github.pbalazaar.homeplus/tmp/`, `HOMEPLUS_PERF=1` in the preview): each run of frames is
  then a `perf:` line in the service's log (fps, the gaps in refreshes, late frames, CPU per frame, the first dt,
  key to screen, the slowest answer between frames, how many frames drew each backdrop); `homeplus-perf-gpu` too
  waits for the GPU after each part of a frame, which says what each costs (`perf gpu:`). Each return to the
  front is a `perf: back:` line: when its window events came, come_back(), the first frame and the first with the
  Top Shelf complete and settled, with the first event's wall-clock ms (a script on the TV can line it up with the
  Home button). `perf: pictures:` says what pictures cost since the last rest and how many the TV's own libjpeg read
  (`net.c`: those being decoded hold 64 MB at most, those waiting to be taken 16 MB), and `perf: memory` what textures and render targets hold
  as Home+ hides, and after 30 s hidden, when it lets go of the render targets (`hidden_idle()`; the first frame back
  makes them again). A backdrop is drawn only when what's in it changes (`draw_backdrop()`: each draw is first noted
  into a fingerprint). Back from an app opened from Home+, the home screen is as it was left, the focus on what
  opened the app (as tvOS's; it went back to the top until 0.18.0): `ready_home()` (`idle.c`), as Home+ goes, loads
  the page the Top Shelf wants there while hidden and shows it in place of the page left (`shelf_jump()`), and the
  first frame back moves every animation to its end (`S.settle`). Then it comes into focus over `BACK_MS` (700 ms,
  `back_in()`, `draw.c`): the scene's blurred, dimmed backdrop over it clears, easing out gently (not with Reduce
  Motion: it's there at once).
  Settings → Display & OLED → Inputs has four modes: Off (both prefs off or absent, the usual app grid), Row
  (`inputsRow`, glass capsules for Live TV and connected inputs between the Top Shelf and the dock), Tiles
  (`inputsGrid`, Live TV, all physical HDMI ports and detected downstream devices in the app grid), and Both.
  The service lists these first in `/api/apps` (`apps_list_with_inputs()`, `service/src/apps.c`): `input: true` for
  capsules (`inputs.c`, `ZONE_INPUTS`), `hdmiGrid: true` for input tiles, both on one record in Both. Physical HDMI
  tiles use LG's port icons when available. The inputs come from the Control Center's `control_inputs()` list of
  eim's `getAllInputStatus`, waited for 2 s at most. Changing either pref emits `apps`. `service/src/inputs.c` asks eim, one
  call at a time for all who wait. An answer that comes later is kept (10 s, for one request) and the event `apps`
  sent: the next `/api/apps` takes it and doesn't ask eim, or a slow eim would have the launcher ask forever; after a
  timeout (which `luna_call()` answers with `returnValue: false`) nothing is sent. A refusal within the wait still
  gives Live TV, which is from the app list. A change it sees (it follows eim too) makes the call under way and a kept
  answer old (`start_over()`): eim is asked anew, at once for those who still wait, else with the next request.
  In `S.apps` the launcher has what webOS lists first, in its order, an HDMI input among them (`listed`, at `place`)
  whether it's plugged in or not, and after them the inputs it doesn't list (Live TV, `visible: false` on the C3;
  a player behind a receiver). While the first are the same (`apps_sig`), unchanged slots keep their pictures
  (`update_app()`); rebuilt input slots ask for their icons, and each icon response must match its slot's request.
  `row` is an input's place in the row. `save_layout()` keeps the positions of inputs absent from the grid;
  an input hidden as a tile stays out of the row, too. Capsules that don't fit scroll
  (`S.input_first`, `input_show()`), with ‹ › where there are more. Up from the
  top row goes to the capsule above, Up again to the Top Shelf's carousel (or the clock), Down back; OK opens the
  input. With the row on, the Top Shelf's words end above it (`SHELF_FOOT`, `shelf.c`). A device turned on or off while Home+ is up
  changes the inputs: the service subscribes to `getAllInputStatus` and, with either location on, sends the event
  `apps` for a change in what's plugged in or its names, on which the launcher asks `/api/apps` again. An input's name (`title`; one name, never the port's
  and the device's together) is what's plugged into its port (`spdProductDescription`), else LG's name for the port. A port with devices behind it
  keeps LG's name: on the C3 `spdProductDescription` is then the device's in use ("PS5" for a soundbar "HW-Q990F"). A
  device behind another on the port (`add_inputs_behind()`, `control.c`: the Control Center's list has them too, see
  Known TV quirks), a player behind an AV receiver, is a capsule of its
  own after the port's (id `<port's app>#<uniqueId>#<physicalAddress, hex>`, which `/api/launch` opens as LG's own
  launch points for those devices do, eim's `updateLaunchPoint` seen in `ls-monitor`: the port's app with
  `{"id": "uniqueId", "value": "<uniqueId>", "PhysicalAddress": "<hex>"}`; the green dot on it while
  it's the port's `lastUniqueId`). Seen on an LG G4 (webOS 10.3.1):
  HDMI 2 "SR6010" (a Marantz receiver) with "Z9X 8K" at depth 2, which LG's Source list shows as an input of its own;
  turning it on changes `subList`, not `hdmiPlugIn`. Tried there on 2026-12-20: the capsule came and went with the
  player at the same moment as in LG's Source list, and OK on it switched the receiver to it. Preview:
  `HOMEPLUS_PREVIEW_SCENE=inputs` (`HOMEPLUS_PREVIEW_INPUTS` turns it on).
  Sort by Name (hold OK on an app; `ACT_SORT`, `sort_apps()`, `apps.c`) sorts once, after asking, and saves the result as the
  layout, as Move does: nothing is sorted at start or when the app list changes, so an app installed later comes last.
  `name_cmp()` (`util.c`) takes a letter for the same in either case, with or without its accent.
  Settings is two panes (`settings.c`, drawn by `draw_split()` in `sheet.c`): `CATS[]` is the sidebar (a page, a line
  about it, a glyph), `PAGE_MAIN` means the sidebar has focus and its pane shows that section's rows; rows have a
  description, and those in `settings_steps()` change with Left/Right (`settings_keydown()`, `arg` -1 steps back).
  Each move rebuilds the sheet's textures, as a page change always did.
  A list (a Settings page's, a sheet's, `SettingsPanel.qml`'s) dims the rows at its edges while more lie beyond
  them, but never the row in focus: with four rows or fewer on show it moves only once the focus is at its edge
  (`keep_in_view()`'s margin), where a dimmed row in focus was grey with words too pale to read (`about-edge`).
  A sheet draws `SHEET_BODY_LINES` (5) lines of words and drops the rest without a sign: About had seven, so two
  notices never showed (`test/qml-sizes.test.js` counts every sheet's now). About's notices are a sheet of their own
  (Acknowledgements), and Home+ on GitHub and Compatibility Report each open a sheet with a QR code for a phone
  (`ACT_ABOUT_CODE`, `actions.c`), which the service draws (`service/src/about.c`, `GET /api/about/qr/project` and
  `/report`): those two addresses and no other, the report's with the service's version, which GitHub puts in the
  form's `version` field (`.github/ISSUE_TEMPLATE/compatibility.yml`). The address goes in the sheet's words, not in
  `S.sheet_big`: a sheet with that is taken for a sign-in. Preview: `HOMEPLUS_PREVIEW_SCENE=about`. Design:
  `docs/plans/2026-12-08-about-qr-code-design.md`.
  App tile looks (Settings → App Tiles; prefs `iconLook`, `iconTint` from `TINTS`):
  `draw_face()` (`draw.c`) draws every tile (dock, big tile, Recents), `FS_LOGO` the logo in one colour or for a
  dark tile. `make_logo()` (`tiles.c`) cuts a logo out of its icon's background, edge pixels unblended from it
  (a light icon's logo on a dark tile kept a rim of it); Default's sizes still come from the plain key.
  Build only against the vendored SDL **2.0.14** headers in `third_party/SDL2` — newer SDL
  functions don't exist on the TV. Design: `docs/plans/2026-10-20-liquid-glass-design.md`.
- An answer that comes late (about a sign-in that was cancelled, replaced or signed out of; to a request older than a
  change made since) is dropped, and each place has one way to tell. In the service a code on show is its `pending`
  object: a poll goes on only while `pending` is still its own, looked at again in every callback (approved, a code
  no longer runs out: `finishing`, or `status()` would end a sign-in under way); a signed-in account is its token
  (`media_server.c` and `plex.c`), or where tokens renew a count of sign-ins (`trakt.c` and
  `youtube.c`), so a list or a 401 that arrives for the account before isn't kept or acted on. config.json is read
  again in the callback of anything waited for, then changed and written at once: written as read before, it undoes what was saved
  meanwhile (`tmdb.setKey`, `changeHome`); Stremio's sign-out forgets first and tells Stremio after. In the launcher a
  sign-in is `S.signin_gen`, sent as the request's generation (`net_post_for`, `net_get_json`) and compared with its
  answer's (`accounts.c`), and the Control Center numbers its requests (`S.cc.asked`): an answer older than the one on show
  (`shown`) isn't taken, nor is the list in one from before it was last saved (`edited`; `parse_control`, `cc.c`). Once the
  last thing asked of the TV is answered (`posted`), its state is asked for again, and once more for each earlier one
  answered after that: a state read in between may be from before a slower control was done (`cc_answered()`; the
  overlay's `run()` and `look()` go by the same rule, and its list has its own `edits`). The answer to the last thing can
  be that state itself ("in full", not `quick`: after a save of the list, say): then it isn't asked for, unless an earlier
  one was answered while it was on its way (`owed`), as it may have been read before that one was done; and a state asked
  for before it came isn't taken. Tests hold a stand-in's answer back until what comes in between has happened
  (`test/held.js`: `gate()`; `hold()` in `tools/qml-check/check.qml`), and the launcher's are in
  `native/test/state_test.c`. In both, one presses, moves and answers at random, the same orders on every computer.
- Release checks (`service/src/updates.c`, `/api/updates`; the launcher's `updates.c`):
  Settings → About → Check for Updates, and Automatic Update Checks (off until asked; then daily, an hour after a
  failure). The version asked for is the one in the Homebrew Channel's app list
  (`repo.webosbrew.org/api/apps/<id>/releases/latest.json`; their site looks for new releases every two hours),
  so a notice never comes before the Homebrew Channel's Update button works. The launcher waits for the app list
  before showing an automatic notice. It offers Open Homecraft if `io.github.mbenitez343.homecraft` is installed
  (even with its tile hidden), otherwise Open Homebrew Channel. Both open the store's list with a toast saying
  what to press. Opening either store silences that release for this run. Keep Current Version (Back too) saves
  `ignoredVersion` in config.json's `updates`. `HOMEPLUS_PREVIEW_UPDATES=ready|checking|error` sets the test response.
  `HOMEPLUS_PREVIEW_SCENE=updates` renders and checks both stores separately from `tools/test.sh screens`.
- Languages (`native/src/lang.c`, `service/src/lang.c`, `tools/locales.mjs`; design and plan:
  `docs/plans/2026-12-09-ui-languages-design.md`, `2026-12-09-ui-languages-plan.md`). Every text Home+ shows is
  looked up by its English: `T("...")` in the launcher (`TN()` marks one in a table or a macro, looked up where
  it's drawn), `tr("...")` in the service (`tn()` marks one in a table, `lang_fmt_dup(tr("..."), args)` fills one in; an error the
  screen will say is made with `problem()` and said with `lang_shown()`, one for the log is plain English), `view.tr("...")` in the
  overlay, whose words the service reads out of its QML and sends in the launch parameters (`words`, only when a
  language is in use). A sentence is one text; a placeholder holds only a name or a number from elsewhere.
  A language is one file, `native/assets/locales/<tag>.json` (`{"name", "status", "tmdb", "strings"}`, each entry's key
  its English). Fifteen draft translations ship (`ca`, `cs`, `de`, `es`, `fr`, `hu`, `it`, `nl`, `pl`, `pt-BR`, `ru`,
  `sv`, `vi`, `zh-Hans`, `zh-Hant`); **Automatic** follows the TV's `localeInfo.locales.UI` only for `"checked"` files,
  and an unoffered draft matching the TV's language is offered once (`languageOffered` in config.json, welcome step on
  first run or notice on an existing TV). While a draft is active, **Settings → General → Language** shows a draft
  banner and **Report a Wrong Line** (QR code via `/api/about/qr/translation`). The launcher and the
  service read a file alike: none over 512 KB, and an entry is skipped if it's empty, over 2,000 bytes, or its
  placeholders aren't its key's (the same conversions in the same order, or every one numbered, `%1$s`, with each
  number used: the launcher's are printf formats). `test/fixtures/placeholders.json` holds the two, and the tools' own reader
  (`tools/locale-lib.mjs`), to the same answers. The service decides the language (`language` in config.json: `"auto"` or a tag whose file it can use, else
  English) and writes the tag in use to a file `language` beside `api-token`, at start, at each `/api/status`, and on change;
  the launcher reads it before it makes its first text (`lang_start()`), which is before it can ask, and switches in place
  on `/api/events` `language` (`native/src/language.c`). The preview image and CI's launcher job install
  `fonts-droid-fallback` (`/usr/share/fonts/truetype/droid/DroidSansFallbackFull.ttf`) for Chinese glyphs, and
  `native/Makefile` copies `assets/` via its own `.assets` rule.
  `node tools/locales.mjs`: `collect` lists the texts, read out of the C, the service and the QML; `check` (in the
  service's tests, `test/locales.test.js`) fails on a literal handed to one of the launcher's text helpers
  without `T()` and on a language's file with something wrong; `pseudo <folder>` writes the test language,
  `qps.json`: every text in brackets, accented, a third longer. `HOMEPLUS_PREVIEW_LANGUAGE=<tag>` renders the
  scenes in a language (`tools/test.sh screens` passes it on; `run.sh` won't write those into `preview/`): in `qps`
  a text nobody marked shows without brackets. `HOMEPLUS_LOCALES_DIR` and `HOMEPLUS_LANGUAGE_FILE` stand in for the
  folder and the file.
  Where each text is drawn: with `HOMEPLUS_TEXT_PLACES` naming a file (`run.sh` does), `text_render()` notes each
  text it draws with a limit (`note_place()`, `gfx.c`: the font, the size, the limit, cut or not, the words). A
  whole English run ends with `tools/locales.mjs places`, which keeps the notes of Home+'s own texts (as they
  are, or a format filled in) as `native/test/text-places.tsv`, and fails if one was cut. `make -C native test`
  runs `native/test/text_width.c` (`gfx.c` with a stand-in for the renderer) over that list, and
  `tools/test.sh native` ends with `tools/locales.mjs check --width native/build/host/text-width`: each
  translation measured in each place its English is drawn, its placeholders filled as the English's were (one of
  Home+'s own texts in a placeholder translated too), a Chinese, Japanese or Korean character counted as one
  full width (the fonts here have none). It says how many of the launcher's texts it can measure nowhere (drawn
  without a limit, as a piece of a line, or in no scene), and `--unplaced` lists them. The list is of the words
  as drawn, so a reworded text leaves a place of words Home+ no longer has until the scenes are rendered again
  (reported, not refused); four scenes differ between two runs of one build and say nothing about a change:
  `back-focus` (taken 10 ms after the return), `first-run-add-keys`, `signin-emby` and `wallpaper-phone` (their QR
  code's link is random).
- The top bar is one capsule, as tvOS's: the time and the picture of whoever is in use (`draw_clock()`, `people_picture()`; a grey
  figure while nobody has a profile). OK opens it. Opened, the Control Center has two tabs there (`cc_tab()`, `draw_tabs()`, `cc.c`): `CC_PEOPLE`, a list of
  `cc_list.c`'s, and `CC_CONTROLS` (it opens there). Up from the controls' top row goes to the tabs (`S.cc.on_tabs`), and Up or Back from there closes it;
  it closed it from the top row up to 0.35.1. The panel over other apps (`native/qml/`) has no tabs.
- Family profiles (`people.c` in the service and in the launcher; `GET`/`POST /api/people`, the event `people`): each
  person has their own sign-ins (Stremio, Trakt, Plex, Jellyfin, Emby, YouTube), kept lists and Home+ (`OWN[]`: `prefs`,
  `layout`, `controlCenter`, `language`, `immich`; and a wallpaper file, `wallpaper-<id>.jpg`, the first one's `wallpaper.jpg`).
  All else in config.json is the TV's (Home button, remote keys, updates, TMDB's key, client ids), and so is prefs
  `chooseProfile`, which `people_use()` carries over. The one in use has theirs at config.json's top, where every module (and an
  older Home+) reads them; the others' are put away in `people.list[].own`. Nothing of theirs is asked for: a TV with six
  people costs what one does. A new person starts with a copy of Home+ as it is and the Stremio sign-in of the one in use (the
  wallpaper is a second name for the same file, `link()`: a save replaces a name's file, never what's in it). Spoken guidance is
  the TV's switch: `prefs_leaving()` writes it down, `prefs_person()` sets it as the next one had it. A new setting is a
  person's own if it's in `prefs`; one kept elsewhere in config.json is the TV's unless `OWN[]` names it.
  A switch counts `people_turn()` up: an answer for the one before is neither kept as the new one's nor acted on, but
  a renewed token (Trakt's refresh tokens are good once) is saved for whoever it belongs to (`people_holder()`). In the
  launcher it's `S.people.turn`, and one switch is asked at a time (`busy`, `pick`). Their settings and layout are asked for
  once the service has them in place (`ask_all()`), numbered by `S.people.mine`; until the layout is in, `save_layout()` saves nothing.
  Jellyfin plays as whoever is signed in inside its app: `jellyfin_play_on_tv()` compares the session's user first, and
  with another's only opens the app and says so. Stremio Origin has people of its own, which Home+ doesn't follow yet.
  "Who's Watching?" (`draw_choosing()`, `people.c`; in Recents' place, `S.people.choosing`): the service counts the times the TV comes
  on (`came_on`, `parts.c`; the event `on` of `home.c`'s, at the boot script's `startup` and out of standby) with two people or more,
  unless prefs `chooseProfile` is `false`, and gives the number as `people.choose` until `POST /api/people {"chosen": n}` or a change of
  who's in use. Something under way in the launcher (a sign-in, a QR code, Move) isn't interrupted: `choose_ask()` then answers for them.
  A switch is said in the top bar for 2.8 s (`people_tell()`). Choosing one goes to the home screen and opens nothing of its own (the owner asked for that): the Top
  Shelf shows their titles in place of the ones before, on the same app if that's in their first row, else on their first app (`parse_layout()`).
  With one person nothing shows but Add Profile, and the last one left keeps their picture in the top bar. Preview: `HOMEPLUS_PREVIEW_PEOPLE=1`, `HOMEPLUS_PREVIEW_SCENE=people`.
  A person's own picture (`faces.c`): the phone's page cuts a photo to a 256x256 JPEG, or draws an avatar (the phone's own emoji on a
  colour, so none is in the package), and sends it as base64 in the name's form: `face-<id>.jpg` beside config.json, its version
  in `people.list[].picture`, served at `/face/<id>/<version>`. The launcher keeps each at 64 px (`face`) and has the 224 px ones
  only while "Who's Watching?" is open (`face_big`); one that can't be had is the initial.
  The first setup's last step has Add Family Profiles beside Start Using Home+ (`people_first()`): setup is done by then, and the page is
  opened with `stay`, so whoever set Home+ up stays in use (elsewhere someone new comes into use, to sign in).
  Tried on the C3 on 2026-12-30: two people, switches from the tab and from Settings, "Who's Watching?" at a power-on, about 60 fps while
  switching. Later that day, with pictures: photos (a sideways one too) and an avatar in every place, replaced and removed, a wallpaper each,
  Add Family Profiles in the first setup; 59 to 60 fps over ten quick switches with pictures or without, a new picture on screen within
  0.5 s of its save. Not tried there: different Continue Watching lists, the page on a real phone, a power-on with pictures, a first setup
  on a TV where nobody has a name yet.
- Wallpaper (`service/src/wallpaper.c`, the launcher's `wallpaper.c`; design: `docs/plans/2026-12-18-wallpaper-design.md`):
  one picture of the owner's own, which the Top Shelf shows where the glow was: on the page of an app with no
  artwork, and behind a title of such an app that has no picture (`PIC_WALL`, `page_wall()` in `shelf.c`), drawn as
  artwork is, with no big tile. An app whose artwork is still on its way keeps its glow, so the wallpaper never
  shows for a moment before a picture of the app's own; one that can't be loaded leaves the glow. Below the first
  row it's behind the apps too, where the Top Shelf's picture was, blurred: a layer of its own over that picture and
  its blurred copy (`S.grid_wall`, `wall_grid_tick()`, `draw_wall_grid()` in `wallpaper.c`), which leaves the Top
  Shelf's pages as they are. On the screen it's sharp, and dimmed as the blurred copy was (`BLUR_DIM`: 45% of the
  picture, where the Top Shelf shows one at 80%); in both backdrops it's at the Top Shelf's strength, so glass over
  the rows (tiles in Clear or Tinted, a sheet, the Control Center, Recents) has the wallpaper behind it. It comes in
  at `S.scrolled`'s pace once its picture is in (asked for at the first move below the first row, `wall_wanted()`,
  and kept while hidden if the focus is there), and goes on the first row; the picture before stays until the next
  has covered it (`S.grid_old`), or fades out when it's removed. Not with High Contrast, and whatever Apps Without
  Artwork says. While the layer's alpha changes, backdrop 0 is drawn again each frame, as on a page turn of the
  Top Shelf's (the move between the first two rows drew none before). It comes from a
  phone through the keys page (`{"for": "wallpaper"}`, Settings → Display & OLED → Wallpaper; the only one of its
  pages with a script): the browser draws the picture on a canvas, cut to 16:9 around its middle, 1920×1080 at
  most and never enlarged (under 640×360 once cut, it's turned down), and posts a JPEG. `cut()`
  is in the page's own script (a text in the service's `wallpaper.c`), and `test/wallpaper.test.js` takes it out of the
  page and runs the phone's own arithmetic: it must name nothing outside itself and stay ES5. The service has nothing to shrink a picture with, so it takes only a JPEG whose own frame
  header says 1920×1080 at most, of 4 MB at most (a phone's photo is 12 megapixels, 48 MB decoded, and can be 48:
  `net.c` decodes nothing over 16): `wallpaper.jpg` beside config.json (0600), served at `/wallpaper/<version>`
  (the first 16 hex digits of its SHA-1: another picture is another address, and the one before answers 404). `/api/apps` says
  where it is, so the first page drawn has it; a save or a removal is the event `wallpaper`, on which the launcher
  asks `/api/wallpaper`, lets go of the old texture (a layer showing it keeps it until the next covers it) and, when a
  wallpaper came or went (not at another picture), asks its apps about their Top Shelf again. Late answers: a
  picture's by `S.wall_gen`, the service's by `S.wall_req`.
  With a TMDB key, an app with no artwork gets Trending Now only with no wallpaper, or with prefs
  `appsWithoutArtwork` `"trending"` (`apiFeatured`; the row Apps Without Artwork, there only with a wallpaper and a
  key; changing it emits `featured`). Over another app, the Wallpaper row opens Home+ on Display & OLED with the
  focus on it (the event `display`: the QR code needs Home+'s own screen). Remove Wallpaper doesn't ask first, and
  Remove Home+ takes the picture with its folder. Preview: `HOMEPLUS_PREVIEW_WALLPAPER=1` gives the harness a
  picture (`make-assets.py` draws it) and `HOMEPLUS_PREVIEW_SCENE=wallpaper` renders its twenty scenes alone (seven are
  an album's); in `wallpaper-saved` a stand-in for the phone posts the picture to the page while the launcher shows the QR code.
  The page was driven in headless Chromium (Playwright from the npx cache, at a phone's size: wide, tall, large,
  small, EXIF-turned and too-small pictures, a file that's no picture). Tried on the C3 on 2026-12-18: the row, the
  QR code (read back from a capture of the screen), a picture from that Chromium, one from iOS Safari in the
  Simulator (a 4032×3024 HEIC from the photo library, which Safari hands the page as a JPEG) and one from the
  owner's phone, the wallpaper behind the Homebrew Channel put first, Apps Without Artwork both ways, Choose
  Another Picture, and a removal through the API. Not tried there: the sheet's Remove Wallpaper, the Wallpaper row
  of Settings over another app, the pointer. Only an app in the first row has a page (the Top Shelf follows the
  focus there alone), so a home screen whose first row is all apps with artwork or titles of their own showed the
  wallpaper nowhere: the C3's is one, a picture saved there changed nothing on it, and that's why it's behind the
  rows below the first too. That layer ran on the C3 the same day (its launcher alone, put in place of the one
  installed): the owner's picture (1440×810, decoded in 50 ms) behind his rows, his tiles in Clear and the Control
  Center as glass over it, and the Top Shelf's own picture again on the first row. 60 fps; down a row and back,
  6 of 320 frames came late where the launcher before had 0 to 3 of about 300, the backdrop drawn again on 28 to
  53 frames a move (about 5 ms of GPU each, by the probe). Not tried there: a picture replaced or removed while
  it's behind the rows, coming back from an app with the focus below the first row, High Contrast.
- Wallpaper from an Immich album (`service/src/immich.c`; design: `docs/plans/2026-12-25-immich-wallpaper-design.md`):
  the wallpaper's page has a second form, for an album's share link (`immichLink`), tried at once: nothing is kept
  unless its first picture came and is one the launcher opens. config.json's `immich` has `server`, `key` or `slug`,
  `album`, `name`, `at` (the place in the album), `asset`, `changed`; prefs `wallpaperMinutes` is 15 or 60, else a day.
  An album and a phone's picture take each other's place, and Remove Wallpaper forgets the album. It asks what Immich's
  own page for a link asks, with the link as `?key=` or `?slug=`: `/api/shared-links/me` (at each change: the other
  calls answer for a link that has a password too), `/api/timeline/buckets` and `/bucket` (internal to Immich since 3.0:
  an update of it may break them), `/api/assets/<id>/thumbnail?size=preview&edited=true`. Previews are JPEG unless the
  server's admin changed that; WebP and JPEG XL are refused in words, as `stb_image` opens neither. They're larger than
  a phone's picture (2560×1440 for 16:9), so `wallpaper_save_album()` has limits of its own (8.3 megapixels, 8 MB).
  Landscape photos only, in steps of about 0.62 of the album's length that share no factor with it (`immich_step()`):
  each once before one comes again. One job at a time, on a worker (`im->job`: a link, a phone's picture or a removal
  drops it). It looks once a minute whether a picture is due: not with the phone's page open for a wallpaper (the launcher
  takes a `wallpaper` event then for the phone's picture), and only one while Home+ is behind another app. No line in the log
  has the link, the server or the album's name. In the launcher, New Picture (a row, only with an album) and, on the
  Wallpaper sheet, Next Picture (`POST /api/wallpaper {"next": true}`, `wall_action()`), which leaves the sheet open.
  Preview: `HOMEPLUS_PREVIEW_IMMICH=1` (a stand-in server on 47906, `tools/native-preview/immich.js`, the tests' too;
  `away`: the album without its server; with `HOMEPLUS_PREVIEW_WALLPAPER=1` the album is set already);
  `HOMEPLUS_IMMICH_START_MS` is the first look's wait (30 s). Tried on 2026-12-25 with real servers (2.7.5 and 4.0.1,
  Docker on a Mac), the service and the launcher built for this computer, and the phone's page in headless Chromium and in
  Safari on a simulated iPhone, whose Back shows a page as it was left (so the script puts its button right again); not
  on a TV, nor with a phone itself.

## Kept fast
Plan, measurements and what was left alone: `docs/plans/2026-12-25-performance-design.md`. What a change has to keep to:
- **The launcher's thread** draws and nothing else that takes long. Pictures are decoded, and icons made into tiles, on
  `net.c`'s four workers (the first never takes a picture, so an action never waits for one; the last takes only
  pictures). A big one goes to the GPU a part at a time while something moves (`upload_part()`, `main.c`; `NET_BIG`). What's
  needed later is made one thing at a time while nothing moves (`chore()`, `main.c`: shader programs, the Control
  Center's and Settings' glyphs, the sounds), and sooner by whoever needs it first.
- **Pictures**: a JPEG is read by the TV's own libjpeg-turbo (`jpeg.c`, opened as it runs: `libjpeg.so.62`), at the
  smallest eighth of its size that's enough and a row at a time into the shrinking (`Shrink`, `net.c`), so a large one is never
  whole in memory. stb_image reads the rest, whole and one at a time: other kinds, icons (their colour is taken from every
  pixel), a JPEG that's broken or odd, and all of them where there's no such library (`HOMEPLUS_LIBJPEG` names another, for
  tests). `native/test/net_test.c` compares both with stb_image's plain code; without the library here (CI) it says that it left
  that part out. `icon.c` goes down an icon once; `icon_test.c` holds it to the slow way, bit for bit.
- **The Top Shelf** is one opaque layer: `r_shelf()` multiplies the picture by the gradients that keep the text readable
  (High Contrast has its own). A layer over the whole screen is what a frame costs most.
- **Texts** are one byte a pixel and shared: `text_render()` gives the texture it made before for the same font, size, room
  and words (`r_tex_share()`), up to 2 MB of those nobody shows, none while hidden (`text_forget()`). A glyph is sampled fully only
  where an edge passes; `native/test/gfx_test.c` holds it to the slow way, and the cut of a long title to the letter-by-letter one.
- **The Control Center** answers a press with what's known (`"quick": true`) and asks the TV after.
- **The service's lists** (`kept.c`, `shelf.c`): Continue Watching and an app's titles are given at once as they were, and
  asked again behind; another list then is the event `continue` or `featured`. They're in `top-shelf` beside config.json
  for the next start, each with whose it is (account, language, settings: `whose()`): another's is never given, and signing
  out deletes the file at once (`shelf_forget()`). One made while a server, TMDB or webOS didn't answer is shown for want of a
  better, never in place of a whole one. A module whose server can't be asked gives its last list along with the error: that one is
  shown as a whole one is (`KEPT_LAST`), and stays old in the module, which asks its server at the next question. Either is asked for
  again by itself, every 10 s in the first two minutes and after waits that double up to a minute from then on, until it's whole or
  nobody has wanted it for ten minutes. So a card can be there before its module has a list: OK on it looks its title up in the
  one shown (`shelf_title()`). What changes a list from inside Home+ says so (`shelf_again()`).
- **An answer cut short** is no answer: the service passes a picture's length on where its server gives one, and ends a reply it can't
  finish with a reset (`conn_close()`, `http_server.c`), as to the launcher's HTTP/1.0 a plain close says that it's whole. `http_once()`
  (`net.c`) then says 0, and a title's picture is asked for again as after a 503; one that turned out too large isn't fetched twice (`never`, `images.c`).
- **Who's signed in** is `GET /api/accounts`, from config.json alone. `/api/continue` says it too, but with no list kept (after a sign-out, an
  update) that waits for the servers. Until the launcher knows (`S.accounts_known`, `accounts.c`), no account is "Not Signed In" and nothing offers a sign-in.
- **A TV that has just come on** may have no network for some seconds yet, nor its clock set (it says 2023), with last time's
  titles on show already. For a title's picture the service answers 503 when it can't be had now (`failed_as()`, `images.c`),
  404 when its server has none and 502 when it never can be; after a 503 the launcher asks again by itself, 2 s later, then after
  twice as long each time, 64 s at most (`pics_wait()`, `shelf.c`), and what stands in for the picture stays till it's in.
- webOS's **app list** is asked once for all who want it and kept while nothing says it changed (`apps_look()`, `apps.c`).
- **Requests** (`http_client.c`): an https connection stays open for 8 s for the next GET to that server (never a POST: only what may
  be asked twice goes over one that may be closed). A reply's JSON is read on the worker. After 10 s with nothing to do the
  pool's last thread closes them and gives the memory back (`on_quiet()`, `main.c`).
- **Waiting** is by events, not by asking again: the launcher's long poll is 55 s, and `release` says the check for
  updates has an answer. With nothing on screen moving, the launcher wakes for the clock (each second until it's set) and
  little else, whichever row the focus is in: a spring is at rest as near its target as a float of that size gets (`spring()`,
  `home.h`). Up to 0.33.0 the home screen, scrolled 512 px or more, never was, and drew every frame there (a third of the C3's GPU).
- A `config.json` that isn't JSON is moved to `config.json.damaged` (`-2` to `-5` for later ones) before anything is saved, and the log says so;
  one that can't be read is never written over. The launcher changes and saves its layout only once it has the saved one (`layout_ready()`,
  `apps.c`), as a save replaces it whole; `GET /api/layout` is a 500 while config.json can't be read.
- `config.json` is saved, and synced to the disk, on the service's one thread. A save that took 50 ms or more is in the log: move it
  only if a TV's log says so, and never by renaming before the data is on the disk, as sign-ins are in it.
- **Shader programs** are kept compiled for the next start (`programs.c`; `shaders.bin` beside `api-token`, written by the service, `POST /api/shaders`),
  and compiled whenever the file or the driver isn't right. A mark in the jail's /tmp (`homeplus-shaders.trying`) tells a start that didn't get past
  them; after three failures they're left alone until the shaders or the driver change. To have them compiled again, delete `shaders.bin`.
  `HOMEPLUS_SHADERS_FILE` stands in for it. Tests: `native/test/programs_test.c` (a stand-in driver), `test/shaders.test.js`. On the C3 (2026-12-28, five starts each) the
  apps were on screen 174 ms after the start with them kept, 424 compiled.
- **Start-up** is in the log: "native up: ... in N ms" and "the apps on screen N ms after the start (N shader programs made in N, N of them kept from before)"; with
  perf logging on, "perf: on" says what the driver could do for a quicker one, and "perf: sound" how long opening the sound device took.
  The boot script starts the service first and has its elevation checked after, but where webOS's file for it still has the jail. Where a
  power-on's time goes, with Home Chooser: "Starting up" in the plan above.
- **The panel's files** are read ahead by LG's compositor, once a start of the service, and nothing on screen moves while it does (0.4 s
  on the C3): `overlay.c` has it done only while nobody's at the remote. From 20 s after the service's start Home+ in front is asked,
  by the event `rest`, and says so 5 s after the last press, with nothing moving and the Top Shelf not about to turn (`rest_tell()`,
  `idle.c`); another app can't be asked, so it's once it has been in front for 5 minutes. A panel opened before that reads them itself.

## The service's C
- One thread owns every module's state: `loop.c`, a `poll()` loop with timers. What blocks (a request, a tree of files,
  a command) runs on `work.c`'s workers with a copy of what it needs, and its answer is taken up on the loop; a name is
  looked up on a thread of its own (`lookup.c`), as `getaddrinfo()` outlasts any limit.
  Every request calls back once and only once, some before the call returns. What an `await` was in JavaScript is a
  callback now, and "An answer that comes late" above holds in each. The rules in full, and every difference from
  0.31.1 that's meant: `docs/plans/2026-12-21-native-service-design.md`.
- A port that's taken as it starts (the service before it, still ending) is tried again until it's free, every 4 s at most (`main.c`).
- `main.c` starts it, `parts.c` makes the modules and hands each what it needs, `state.h` is the state they share,
  `api.c` the HTTP routes, `methods.c` the luna ones. `shelf.c` is the Top Shelf's answer, `open.c` opening apps and
  titles, `prefs.c` config.json, `js.c` the few JavaScript rules the answers depend on (numbers as text, trimming,
  what's true), `titles.c` comparing titles, `crash.c` starting again after a crash (three in a row, and it's left to
  webOS; the log says so).
- The bus is `luna_bus.h`: on the TV `luna_ls2.c` (libluna-service2, on a thread with GLib's loop), elsewhere
  `luna_mock.c`, a socket to the preview harness, which stands in for webOS (`HOMEPLUS_LUNA_MOCK`).
- HTTPS is OpenSSL 3, linked in from the toolchain (the TVs' own differs from webOS to webOS), with the certificates
  in `service/cacert.pem`. It's most of the service's 4 MB, and of the package. zlib is the TV's.
- webOS starts it when something calls it and stops it by its path (SIGTERM), as it did the Node one. An update over
  0.31.1 needs nothing special: the package's files are replaced, and the launcher has the new service elevated.

## Building
- Native for the TV needs the Linux toolchain `openlgtv/buildroot-nc4`
  (`arm-webos-linux-gnueabi_sdk-buildroot`, from its GitHub releases): `make -C native webos WEBOS_SDK=...` and
  `make -C service webos WEBOS_SDK=...`.
  It doesn't run on macOS. On an Apple Silicon Mac, use the `-aarch64` SDK tarball in a
  `linux/arm64` Debian container with `make` and `nodejs` (run `relocate-sdk.sh` once after unpacking).
- Easiest anywhere (macOS too): `tools/docker-build.sh` → `dist/*.ipk` (toolchain release
  `2026.08-webos`, Intel or Apple Silicon). Without Docker: `WEBOS_SDK=... tools/build-release.sh`.
- Packages: `node tools/build.mjs` → `dist/com.github.pbalazaar.homeplus_<version>_all.ipk` (one
  package: launcher, service, boot script, licence notices). The version is `native/appinfo.json`'s alone: it's
  compiled into the service.
- CI (`.github/workflows/ci.yml`) builds and tests every push; pushing a `v*` tag publishes a release
  once its build, service tests, launcher job (its own tests, the QML check) and compatibility check have
  passed. The compatibility job runs webOSbrew's `webosbrew-ipk-verify` (dev-toolbox-cli, built at
  `VERIFY_REV`, cached with its firmware data) over the package for `VERIFY_FW` (`>=4.0`: webOS 4, 2018, on;
  every generation is rootable on some firmware, cani.rootmy.tv). The service no longer needs the TV's Node, which
  webOS 4 had too old a version of; what webOS 4 lacks is in Known TV quirks, and one TV there is known to run this
  Home+ (issue 136). The Windows job runs only what
  doesn't start the service, which isn't built there; main's required checks name it. The
  launcher's screens aren't rendered in CI (they took most of a run, and a slow apt mirror then put it
  past its 15 minutes): render them with `tools/test.sh screens`. The toolchain is checked against
  `docker/toolchain.sha256` (change it with `SDK_RELEASE`); the actions are pinned to commits.
- Desktop preview (Linux): `tools/native-preview/run.sh` → `preview/native-*.png`
  (`HOMEPLUS_PREVIEW_OUT` for another folder). On a Mac: `tools/native-preview/Dockerfile` (Debian with
  `libsdl2-dev libssl-dev zlib1g-dev xvfb xauth libgles2 libegl1 libgl1-mesa-dri python3-pil nodejs`; the Makefile finds the
  arm64 libSDL2 by itself). The harness's service believes it's root unless `HOMEPLUS_PREVIEW_UNROOTED`.
- Tests (`tools/test.sh`, CI: `.github/workflows/ci.yml`): the service's own (`service/test/`, a program for each
  module: `make -C service test`, one of them with `T=lang_test`; then `make -C service sanitize`, the same under ASan
  and UBSan) and those that start it on a stand-in webOS and ask it things over HTTP (`test/`, Node's test runner:
  `make -C service` first, then `node --test test/*.test.js`), the launcher's own (`native`:
  `native/test/`, `make -C native test`: `net.c` against a stand-in service, `icon.c`, `util.c`'s `media_source()`; then
  `make -C native sanitize`, the same under ASan and UBSan, where the first fault fails them), every preview scene rendered
  and checked (`screens`, on a desktop only), the .ipk built and checked (`package`: `tools/check-package.mjs` — contents,
  versions, modes, 32-bit ARM, only SDL 2.0.14 functions, only libraries every TV has). They run on a Mac too, with
  Homebrew's `openssl@3`. Node is only for the tests and the tools: nothing of it ships.
  All of these run a build for this computer. `tools/test.sh bus` (`tools/bus-check/`) runs the package's own program,
  32-bit ARM, on webOS's `ls-hubd` (both from the toolchain, emulated in Docker), with a stand-in for SAM: the hub starts
  it, whom it answers, a subscription, a crash, a stop. CI runs it on the package it built, which a release publishes.
  It found a buffer too small for `realpath()`, at which only the TV's build stopped, at every start.
  The service reads its stand-ins' addresses from the environment (`HOMEPLUS_TMDB`, `HOMEPLUS_PLEX_TV`, ...);
  `HOMEPLUS_CONFIG_DIR` and `HOMEPLUS_PORT` let it run without root, on another port, and
  `HOMEPLUS_APP_DIR`, `HOMEPLUS_INITD_DIR` and `HOMEPLUS_INPUTHOOK_BINDS` stand in for the app folder,
  Homebrew Channel's init.d and LG Input Hook's binds (`startService` in `test/helpers.js` starts it);
  `HOMEPLUS_INPUTHOOK_SERVICE` and `HOMEPLUS_INPUTHOOK_MARK` for the folder of that hook's service and the mark it
  leaves once loaded, which the harness makes: it's loaded, unless `HOMEPLUS_PREVIEW_HOOK` is `stopped` or `broken`;
  `HOMEPLUS_INPUTHOOK_TRIES` and `HOMEPLUS_BOOT_SCRIPT_MARK` for what Home+ itself keeps in /tmp about a start-up;
  `HOMEPLUS_HOME_CHOOSER_DIR` for the folder Home Chooser keeps its choice in.
  `HOMEPLUS_SERVICE_BIN` runs the tests on another build of it (a sanitized one, an older one).
  `service/build/<system>/settings-pages` prints Settings' pages for the tests that compare the two panels' words.
  `HOMEPLUS_LOG` and `HOMEPLUS_RECENTS_FILE` move its files in /tmp (opened only as its own, never
  through a link: `util.c`'s `tmp_open()`); `HOMEPLUS_FETCH_TIMEOUT_MS` and `HOMEPLUS_LUNA_TIMEOUT_MS` shorten
  the image proxy's and luna calls' 15 s, `HOMEPLUS_LISTS_WRITE_MS` the wait before the Top Shelf's lists are saved, `HOMEPLUS_LISTS_RETRY_MS` the one before a list
  that couldn't be had is asked for again (`HOMEPLUS_LISTS_STARTING_MS`: how long that one doesn't grow), `HOMEPLUS_PRELOAD_MS`
  the 20 s before the panel's files are read ahead (in the preview they are only with it). The harness's `HOMEPLUS_PREVIEW_ART` serves the mock Stremio
  titles' pictures from a test's server, `HOMEPLUS_PREVIEW_HTTPS` sends Stremio's and Trakt's API calls to
  one, `HOMEPLUS_PREVIEW_LUNA_SILENT` (a regular expression) makes those luna calls never answer
  (`HOMEPLUS_PREVIEW_LUNA_REFUSED` refuse, `HOMEPLUS_PREVIEW_LUNA_SLOW`, `<regular expression>=<ms>`, answer late),
  `HOMEPLUS_PREVIEW_WEBOS4` makes the stand-in a webOS 4.0 TV, by the services and the LG Home app it lacks
  (`HOMEPLUS_PREVIEW_SCENE=webos-4`),
  `HOMEPLUS_PREVIEW_NO_APPS` has webOS list no apps, `HOMEPLUS_PREVIEW_LAUNCH_REFUSED` names an app that won't
  open, and with `HOMEPLUS_PREVIEW_LAUNCH_FRONT` an app that opens comes to the front. `HOMEPLUS_PREVIEW_RUNNING`
  (ids, comma-separated) is what webOS runs, and one closed stops `HOMEPLUS_PREVIEW_QUIT_MS` later (or "never");
  `HOMEPLUS_PREVIEW_APP_VERSIONS` (`{"<id>": "<version>"}`) is what `getAppInfo` gives as their versions.
  `tools/native-preview/glass-test.sh <art.jpg> <out.png>` renders a glass test card.
  `tools/native-preview/compare-screens.py <before> <after>` compares two folders of preview shots, for a change
  that should draw the same: it leaves out the clock, and allows the few scenes caught mid-animation the difference two
  runs of one build show (~0.3%, and up to ~2% for `crossfade`).
- Docker on a Mac can see a file before it's fully written: if a build reports
  "expected ... at end of input", just run it again.
- The README's banner and GitHub's social preview (the picture a link to the repo shows): `tools/make-banner.py`
  → `docs/banner.jpg` and `docs/social-preview.jpg`, from `docs/screenshots/home-clear.jpg` (the desktop preview
  fed by the TV's own service through a read-only proxy, App Tiles on Clear). The social preview is uploaded by
  hand on GitHub (Settings → General → Social preview); GitHub's repo card shows only its middle three quarters.

## Installing on the TV
Copy the `.ipk`s to `/tmp` on the TV, then for each:
`luna-send -w 60000 -i luna://com.webos.appInstallService/dev/install '{"id":"com.ares.defaultName","ipkUrl":"/tmp/<file>","subscribe":true}'`
(stop it after ~20 s). `tools/install.sh` does all of this from a Mac or Linux machine. Opening
Home+ then re-elevates the service by itself; by hand it's
`elevate-service com.github.pbalazaar.homeplus.service`.
Before installing, close the apps and stop the old service. **Never `pkill -f` a pattern that
appears in your own SSH command line** — it kills the session. Use:
`for p in $(pgrep -f homeplus.service); do [ "$p" != "$$" ] && kill "$p"; done`
- `tools/install.sh` doesn't use a `timeout` command on the TV. The C3 does have one (busybox's, seen on 2026-12-21).
- `luna-send` prints nothing unless it has a terminal: use `ssh -tt`. The install subscription
  never exits by itself. Run it in the background, wait until the installed file (e.g.
  `/media/developer/apps/usr/palm/applications/com.github.pbalazaar.homeplus/homeplus`) matches the
  new build, then kill it. The install un-elevates the service; the launcher fixes that on its next start.
- Screenshot: `luna-send -n 1 luna://com.webos.service.capture/executeOneShot '{"path":"/tmp/s.png","method":"DISPLAY","format":"PNG","width":1920,"height":1080}'`.

## First run and removal
- The launcher runs in the app sandbox, where `luna-send` can't reach other services (seen on the
  C3: the wake ping and Homebrew Channel's elevateService both failed). `native/src/luna.c` calls
  the bus itself via the TV's libluna-service2 (dlopen) with an anonymous handle (the app id is
  taken by LG's runtime); luna-send is only the fallback. Verified on the C3 (0.8.1): wake,
  elevateService and the restart all go through. Every call is logged to `/tmp/homeplus-native.log`
  (inside the app's jail; `find / -name homeplus-native.log`).
- Homebrew Channel doesn't elevate other apps' services on install (only its own), and every
  install un-elevates ours, so the launcher's elevation step runs after each update too.
- The launcher starts with `GET /api/status` (no token needed), asked before it has a window. No answer: it wakes the
  service (a luna ping, one at a time, whose answer says it's up) and looks every 200 ms ("Setting Up Home+" once that
  has taken a second; after 24 s "Home+ Couldn't Start": by the clock, `waited()`, not by the number of tries). Answer but not
  root: it calls Homebrew Channel's `elevateService` with the service id, then `POST /api/restart`
  (refused once root) so the next start runs elevated. Errors: "Homebrew Channel Needed" (luna says
  the service doesn't exist) or "Couldn't Get Permission". Every failure screen has Try Again.
- Once root, the service links `/var/lib/webosbrew/init.d/50-homeplus` to `init.d/50-homeplus` in its
  package (replacing the copy 0.11.1 and older made): Homebrew Channel's publishing rules want a link,
  so the script goes with the package. The C3's run-parts (busybox 1.35) skips the dead link left
  after a plain uninstall with one stderr line and runs the rest (exit 0; tried on the TV). The
  script logs the last boot to `/var/lib/webosbrew/homeplus-boot.log` (the one before: `.1`; not /tmp: the
  rules ask for it there), a line when it starts and one when it's done to `homeplus-boots.log`, and stops
  if Home+'s service isn't installed.
- The Home button is left alone (`homeMode` "off") until the launcher has asked
  "Use Home+ as Your Home Screen?" once (`homeAsked` in config.json). Settings has the switch.
- Home Chooser (`org.webosbrew.homechooser`, webosbrew/apps-repo#330; `home_chooser.c`): while its
  appinfo.json is beside Home+'s folder, `homeMode` is "chooser" and the Home button is Home Chooser's. No watch
  takeover, no return when an app quits, none after standby, no No Flash, no Default Home
  (refused; on when it came: turned off), and Home+'s LG Input Hook Home bind (773) is dropped (a "Launch App: Home+"
  made there meanwhile isn't upgraded by `upgradeBinds`: it stays as it was made). A No Flash redirect an earlier run
  left (an update stops the service without unmounting) is unmounted too: `leftRedirect()` takes the top bind at LG
  Home's page in `/proc/self/mountinfo` for Home+'s only if its root is Home+'s `home-redirect.html`, so no one else's
  goes (in tests the harness reads `<dir>/mountinfo` for that table). As the TV starts Home+ opens itself only where Home
  Chooser is about to open it (`starting()`, `home.c`; `home_chooser_opens_at_start()`): on webOS 6 to 9, where it has a
  gate over LG Home, with Home+ as its choice (`/var/lib/webosbrew/homechooser/home`) and its redirect on (`homekey` beside it:
  the two files the gate goes by, which Home Chooser calls internal; as they were in 0.3.0, or Home+ waits for it as before).
  It's the first time LG Home is in front within two minutes of the boot script's `startup`, and once, whether it works or not, but
  not while SAM says that another app is on its way (`on_its_way()`: it's looked at again once that one should be there, 10 s at most),
  nor while the TV isn't on (standby within those two minutes ends the start);
  the gate, 36 s later on the C3, then finds Home+ in front and launches nothing (2026-12-26: Home+ was in front 26 s after
  power-on, where it took 54 on 0.33.0). Design: `docs/plans/2026-12-26-start-with-home-chooser-design.md`. Home+ is one of its
  launchers by `appCategory: ["home"]` (no `requiredPermissions`: that install fails unless Home Chooser was opened
  first). `POST /api/home {"chooser":true}` launches Home Chooser with `params.request` = Home+'s id, and it asks
  the owner. Its window opens under the Control Center: Home Button there `closes` the panel once the service has
  asked (`settings.c`); on the C3 the panel stayed open over it all the same (2026-11-29), so since 0.30.0 Home
  Chooser is asked only once the panel's `closed` event has come, or after 1.2 s without one (`overlay.c`). On the C3 (2026-12-21, 0.30.0 over YouTube, one run) the panel closed 417 ms after OK and Home
  Chooser was launched at 463 ms; its window took 3.3 s to come (a cold start), only the video on screen until then.
  Home+ was its choice already, so it said so: its question wasn't seen. On webOS 4 and
  6–9 (and a release it can't read) Home Chooser keeps configd's keyFilters list: it snapshots it and refuses to
  change one that changed since ("keyFilters changed externally"), so Home+'s key filter stays out
  (`ownsKeyFilters()`; Settings and Input then need LG Input Hook).
  Taking it out sets the volatile value to null, LG's list again, which Home Chooser's watcher answers by applying
  its own with a fresh snapshot. On 5 and 10+ it doesn't touch the list, and the filter may take Settings and Input,
  never Home. Install order on a TV with Home+'s filter in the list: update Home+ first, then Home Chooser. Tests:
  `test/home-chooser.test.js`; preview: `HOMEPLUS_PREVIEW_SCENE=remote-chooser`.
- Once set up, the first open shows the guided welcome steps (`welcome_page()`, `setup.c`, drawn by `design.c`;
  `PAGE_WELCOME`): Welcome (Get Started, Skip, Accessibility, and Language when translations are installed), the
  Home button chooser (starting a 60-second reversible check via `POST /api/home {"trial":"start"}` when
  `trialAvailable` is true, or asking Home Chooser when installed), and live App Tiles preview (**Start Using
  Home+** saves the chosen look). Done or skipped, they're
  `onboarded` in config.json (`POST /api/home {"onboarded":true}`; the Home answer sends `false` with it);
  without the field, `homeAsked` counts, so an update from before them doesn't show them.
- TMDB's key and Trakt's Client ID (plus an older app's optional Secret) are pasted on a phone (`service/src/keys.c`): `POST /api/keys/open` serves a
  form on the LAN (port 0, path of 128 random bits, closed on save, on the sheet's Cancel/Back or after 10 min) and
  the launcher shows its link as a QR code (`service/src/qr.c`, our own encoder: byte mode, level M, versions 1–10;
  `/api/keys/qr`). A save emits `keys` on `/api/events`. `HOMEPLUS_KEYS_HOST` names the address in the link
  (tests, the preview). Opened with `{"for": "emby"}`, it's Emby's sign-in instead: the server's address (the last
  one's, else one found on the network), a user name and a password, which goes to that address once, in
  `emby.c`, and is never kept or logged; a save is then a sign-in that worked.
- Settings → Remove Home+ (`POST /api/uninstall`): unmounts the no-flash page, takes the key filter out of
  configd's list, deletes the boot script and its log, lginputhook binds that launch Home+, `/var/lib/homeplus`
  and the elevation files, then `appInstallService/dev/remove`s the package. A plain uninstall (Homebrew Channel)
  runs none of that: what's left must be harmless (the dead link, the binds' fallbacks below, the key filter's
  until a reboot); `/var/lib/homeplus` stays.
- Preview modes: `HOMEPLUS_PREVIEW_FRESH=1` (the welcome steps), `HOMEPLUS_PREVIEW_UNROOTED=1`
  (unelevated service; with no luna-send on the host this shows the Homebrew Channel screen),
  `HOMEPLUS_PREVIEW_OLD=1` (the old Home+'s service answers: "Uninstall the Old Home+").

## Known TV quirks
- Homebrew Channel's startup (`/var/lib/webosbrew/startup.sh`, about 25 s into a C3's start-up) sets
  `/var/luna/preferences/webosbrew_failsafe`, runs init.d (run-parts, one script after another), and removes it
  10 s after the last one. A start-up cut off in between (a crash, or the TV turned off or restarted in its
  first minute or so: every power-off is a full shutdown with Quick Start+ off) makes the next one failsafe.
  That start-up runs no init.d script and starts telnetd. It shows the toast "Failsafe mode!", then, 15 s later
  and with the flag gone, an alert whose first button, "Reboot now", restarts the TV (`machineReboot`). Slow
  scripts before `50-homeplus` lengthen the window and hold Home+'s start back. Nothing of this stays after
  a restart but `homeplus-boots.log`.
- Drawing on the C3 (Mali-G52 MC3, r46p0; measured with `perf.c`): the screen refreshes at 60 Hz, but after
  50 Hz video (an IPTV channel) it stays at 50 Hz, frames 20 ms apart, and SDL still says 60. `SDL_GL_SwapWindow`
  returns at once and the wait for a refresh is in the frame's first draw to the screen (a free buffer), so
  the CPU's part of a frame (1.5 ms, 3.5 with an overlay) hides in "draw". The driver has
  GL_EXT_disjoint_timer_query but times every frame at 0; the GPU's busy share is
  `/sys/kernel/debug/mali0/dvfs_utilization` (busy and idle time so far: read it twice). GPU per frame (the
  probe, so a little high): each half-size backdrop with its five blur passes ~4 ms when it's drawn, the home
  screen at full size ~5, a sheet ~5.5. HyperHDR (with PicCap) keeps one of the three cores busy.
- LG's SDL puts the *scancode* in `keysym.sym` (Right arrow arrives as 79); see `remote_key()`.
  LG's own codes come the same way, with `scancode=1`: Back 482 (seen), pointer show/hide 484/485
  (sent when the pointer wakes or sleeps, not real presses), Red/Green/Yellow/Blue 486–489 (from
  LG's `SDL_webOS.h`; not seen yet). Settings and Input never reach apps. Keys Home+ doesn't act on
  are logged as `unknown key sym=...`.
- With the Magic Remote cursor showing, OK arrives as a mouse click at the cursor. `input.c` keeps
  an input mode: arrow/colour/Back keys (and pointer hide, 485) hand control to the keys, and a
  click then presses the keys' focus; the pointer takes over again after 40 px of real travel
  (`PTR_TAKE_PX`), so tremor doesn't (with 12 px, the C3 gave it control about 2 s after Home, unasked). Not yet
  confirmed whether LG also sends a Return key with that click (if it does, `ok_down` dedupes them).
- Home+ hides the pointer when it opens (`pointer_home`), but on the C3 (webOS 9) lginput2 wakes it again
  0.16 s later (`/var/log/messages`: `SDL_webOSCursorVisibility` 0, then `CUSTOM_KEY_CURSOR_ON`), so a
  cursor-show within `PTR_ENTRY_HIDE_MS` of the entry is hidden again. The compositor's window properties
  (`cursor_display`, `cursor_fps`, `restore_cursor_position`) can't stop LG drawing it.
- The no-flash page can't work on the C3: LG's home is a native app (`/usr/bin/com.webos.app.home`, a 54 KB
  host for `qml/main.qml` in its folder), so No Flash there is Home+'s key filter (`keyfilter.c`). LG's
  compositor runs each key through JS filters listed in configd's `com.webos.surfacemanager.keyFilters`
  (`{file, handler}`; the C3's 18 are its base layer's, `/etc/configd/layers/base/com.webos.surfacemanager.json`),
  each `Qt.include`d into a copy of `controllers/base/StarfishKeyFilterShell.js` with `lunaCall` (luna id
  `com.webos.starfish.keyfilters`), `genericTimer` and the views in scope. Home+'s goes before `handleSystemKeys`
  (Home is `Qt.Key_Super_L`; Settings `WebOS.Key_webOS_Settings` and Input `WebOS.Key_webOS_InputSource` are
  `handleHotkeys`', after it), set with `setConfigs` `"volatile": true`: configd's memory only, so a reboot (or
  a configd reconfigure) drops it, and the service watches `getConfigs` to put it back. The compositor rebuilds
  its filters whenever the list changes; one that's missing or throws is skipped (webOS OSE's `WebOSKeyFilter`).
  Each setConfigs leaves a ~148 KB `/tmp/configd_<time>_before_setConfigs.json`. Tried on the C3 on 2026-10-29
  (0.20.0's service with the key filter, LG Input Hook's binds emptied): Home went from YouTube straight to
  Home+, LG's home never in front, and Settings and Input worked. With LG Input Hook's binds, the hook takes
  those keys before the compositor sees them. LG's Quick Settings and Input picker (`/usr/lib/qt5/qml/QuickSettings`,
  `InputPicker`) are preloaded when the compositor starts, so their QML can't be swapped after boot.
- webOS 4 (4.0, 2018: starfish 4.4.x; 4.5, 2019: 4.10.x), from LG's firmware and others' notes on it, never tried here:
  glibc 2.24, SDL 2.0.5, Qt 5.6. luna says `Service does not exist: <name>.` of a service the TV doesn't have
  (`luna_no_service()`; one that's only not up yet "is not running"), and it lacks `com.webos.service.systemUIManager`:
  nothing goes over another app, and LG's Quick Settings and Input picker don't open that way either, so the
  Settings and Input keys stay LG's whatever they were set to (`reload_guard_missing()`). Home+'s binds of the two come out
  of LG Input Hook as well (`match_key_binds()`), as it takes a key before the compositor does. Nor is there
  `tvReservationAgent` (the sleep timer), `systemprofile` (Default Home App), `capture`, or `getAllContents`.
  4.0's home is the compositor's own ribbon, not an app: nothing says when it's in front, so the key filter
  takes Home in every mode but off (`lg_none` in `home.c`), and calls what LG's `handleSystemKeys` does
  (`global.prepareToGoHome()`, then `global.goHome()`) should Home+ not open. But for that, the filter's text is the one
  a port of 0.29.0 (github.com/pablo7798/home-plus-webos4) runs on a 50UK6950PLB, 4.4.3, where its author says the
  Home button works; the fallback itself nobody has tried. Its `tvpower` has no `turnOffScreen`:
  `com.webos.service.tv.power/turnOffScreen` does it, and says `POWER_ERROR_0005` having done it (aiowebostv's
  finding). 4.5 and 5 have two homes, both apps: `com.webos.app.fullhome`, which they come with, and
  `com.webos.app.home`.
  Its SDL, 2.0.5 (`libSDL2-2.0.so.0.4.1`), picks LG's own sound driver by itself, which crashes on some of these TVs as
  the device is opened: Home+ 0.32.0 did at the first key on a UM7400PLB (4.10, firmware 05.40.97, issue 136), its
  crash reports naming `libkadaptor.so.1.0.0`, `delete_flow()` + 0x99. Other apps crash at that place on the same chip,
  Realtek's k5lp (renjfk/hotaru-webos#29), and one of them plays through PulseAudio on a 43UM7400PLB
  (laurorual/sysdvr-webos#8). So `snd_driver()` has an SDL older than webOS 5's 2.0.10 use PulseAudio
  (`SDL_AUDIODRIVER`, which that SDL reads from the environment only); where it can't, there are no sounds. On that
  UM7400PLB "now it works perfectly" (its owner, 2026-12-25). The port of 0.29.0 leaves the choice to SDL and ran on a
  2018 50UK6950PLB, so not every webOS 4 TV crashes.
  That SDL also sets aside 67 MB as it opens a sound device without a callback, for its own queue (`SDL_QueueAudio`):
  8,192 packets of 8 KB where one was meant, about half of it touched, until the queue is first cleared (2.0.6 fixed
  it), whichever driver it is. That isn't the crash, which stayed without it, and sysdvr-webos plays there in spite of
  it: what it saves is memory. So `sound.c` hands the device its samples from a callback, on every TV. Asking for a
  bigger buffer is no way round it, as SDL's PulseAudio driver halves it. With a callback, that SDL gives the device's
  thread 64 KB of stack (later ones do so without one).
- Each change to that list makes the compositor rebuild every filter (`StarfishKeyFilter.qml`'s
  `onKeyFiltersChanged`: its timers cancelled, its filters' luna subscriptions dropped, a new loader and
  `init()` per file), and LG's `appLaunch.js`, started again, preloads Quick Settings and the Input picker
  (`systemUIManager/launch` with `"reason": "preload"`, in `initAfterProfile`). Quick Settings closes itself after a
  preload, so each is a fresh launch, and its view may load before the preload reaches it: then
  `AdaptationLayer.onReady` and `Containers/RootView.qml`'s `viewLoader.onLoaded` find `isPreload` still false and it
  shows (`QuickSettingsMain.qml`). On the C3 (2026-11-28) that brought it up when the TV came on and after an
  update of Home+: the filter held the service's per-start token, so each start put a new file in the list. The
  filter has its own token now (`key-token` beside config.json, good for `POST /api/key` only), kept across
  restarts, so a restart leaves the list alone; a reboot empties the volatile value, so the start after one changes
  it. For 8 s after a change (Home+'s, said before it's made; anyone else's, as configd says it),
  `reload_guard.c` closes Quick Settings or the Input picker if it comes on screen unasked (no key Home+
  heard in the 3 s before, no launch of its own), once a change; a key LG takes itself in that while is closed too.
  `systemUIManager/getForegroundAppInfo` (subscribe) lists the system UIs on screen (`{"foregroundAppInfo":
  [{"appId"}]}`, the visible ones) whenever that changes; a hidden preload isn't in it. The system log has
  `FRESH_LAUNCH_SYSTEMUI`, `VIEW_CONTAINER_STATE` (created, launching with its payload, close) and `NL_VSC` (on or off
  screen). configd: `setConfigs` of `null` with `"volatile": true` takes away the volatile value and a persistent one
  over the layers too (Home Chooser's: its daemon puts it back ~0.16 s later, so two rebuilds); a volatile value
  under a persistent one changes nothing.
- webOS 26 (release 11; an LG G3 on 11.2.0-3713 and a 43NU8E on 11.2.0-3224, their owners' reports in issue 104, never tried here): the
  compositor is Weston with native key filters (configd's `com.webos.surfacemanager.keyFiltersCpp`, `.so` files). `keyFilters` is
  still in configd, with Home+'s entry if it's put there, but nothing runs it, and LG's JavaScript files are gone. `systemUIManager/launch` answers
  `returnValue: true` and shows nothing ("[SystemUI][process] error" in the system log), LG's Quick Settings and Input picker
  neither: these are apps there (web and Flutter, `defaultWindowType: overlay`), which LG's own filters open with
  `applicationManager/launch {"id"}`. What's on screen is in `com.webos.surfacemanager/getForegroundWindowInfo`, not in
  `systemUIManager/getForegroundAppInfo`. So by the release (`home_lg_panels_are_apps()`, `home.c`) Home+ puts no key filter there (no No
  Flash by it; the Settings and Input keys need LG Input Hook), and LG's panels are opened with SAM.
  A web app with `"defaultWindowType": "overlay"` and `"transparent": true` shows over what plays, DRM'd video too (the 43NU8E's owner tried one,
  not ours), with nothing blurred behind it. So Home+'s panel over other apps is one there (`is_web()`, `overlay.c`): `native/panel/app/` is only its
  window, a hidden app of its own (`PANEL_ID`, as a package holds one app) whose package is `panel.ipk` in Home+'s, installed by the service 20 s
  after its start or at a key press when a key is Home+'s; it goes on to `native/panel/panel.html`, which the service serves at `/panel/`, so it's
  always the service's own version and the window's app needn't change. It opens with the same launch parameters as the QML one (behind the `#`), says the same
  to `/api/overlay`, and its words are those `ControlCenterView.qml` has (`test/overlay.test.js` holds it to that). Its API calls carry an Origin:
  `from_panel()` takes the service's own, with the token. Left to Home+: editing, Settings, Recents, and it plays no sounds. Until the window is installed,
  and after two openings in a row that didn't show (until the service's next start), the keys open LG's panels at once. `on_front()` leaves its id out of what's in front, or it would
  close itself. Tried on the 43NU8E by its owner on 2027-01-02, over YouTube and HDMI: the install, the remote, the controls and the inputs work. The first opening
  after each start of the TV took 7 to 8 s, later ones about 4 (Settings) and 2 (Input). Home+ gave up at 6 s then and opened LG's menu, so it was the
  second press that worked: it waits 15 s now, and a key pressed meanwhile is left alone (`still_opening()`). And its page is read ahead once a start
  (`warm_up()`): its window is opened with nothing in it while Home+ is in front and nobody's at the remote (the event `rest`), and closes itself, so
  nothing stays in memory. Not over another app, whose remote it could take. Whether that makes the first press as quick as the later ones isn't known yet.
  The log says when its page was asked for after the key (until then it's webOS opening the window) and when it was on screen. In Chromium slowed 20 times no one
  part of the page (fonts, glyphs, shadows, transitions) took much of its time, so what's left is to be looked for in that log. Its app isn't kept running
  (`keepAlive`): that's a browser page's memory for as long as the TV is on.
- When an app quits (its Exit, Back on its first screen, SAM's `closeByAppId`), SAM says `close` and `stop`
  (`getAppLifeEvents`), the foreground goes empty ~80 ms later, the screen is black, and 1.0 s after that SAM's
  last-app handler launches its idle app (settingsservice `general`/`lastAppHandlerPolicy` "idleApp", configd
  `profile.idleApp` = LG's home): LG's home was in front ~120 ms before the watch's Home+ replaced it. The
  service launches Home+ as soon as the app in front has quit and nothing's there (50 ms left for another app
  to say it's coming); SAM then finds an app in front and launches nothing (on the C3: LG's home in none of 26
  exits; Home+'s first frame ~0.23 s after the exit, was ~1.33 s). Not for an app sent to the background:
  LG's compositor brings back the most recent card on a minimize (platformBack), and after a window that sets
  `_WEBOS_LAUNCH_PREV_APP_AFTER_CLOSING` (`/usr/lib/qt5/qml/WebOSCompositor/controllers/StarfishFullscreenController.qml`).
- Hidden, the launcher pumps SDL every 100 ms, so SAM's relaunch (the Home button) waited 0–100 ms. When SAM
  says it's launching Home+ while another app is in front, the service sends the launcher `wake` (`/api/events`),
  and it pumps every 10 ms for 300 ms (`keys_until`).
- Before the key filter, no flash on the C3 came from lginputhook (`org.webosbrew.inputhook` 1.5.1; 1.4.0
  couldn't inject on webOS 23; on 23.20.59 ezinject falls back to its "generic method" and micomservice's hook
  to replacing `write`). `/home/root/.config/lginputhook/keybinds.json` binds Home (773) to Home+, so
  LG's home never starts. Binding keys are the hook log's `uinput_code`, not `keyid`
  (`/tmp/lginput-hook-lginput2.log`). The hook injects once per boot, guarded by the `/tmp/inputhook`
  marker; after updating it, delete the marker and restart its service, or reboot. It rereads
  keybinds.json whenever the file changes ("Keybinds reloaded due to config file change").
- LG Input Hook can be installed and not running. Its service loads it as it starts, when `/tmp/inputhook` isn't there
  (written as the loading begins, so one that fails after that isn't noticed); `start` only makes that service start,
  and says "Started." whether or not the hook is loaded. Its start-up script (`init.d/inputhook`,
  written by its `autostart`, which its app calls whenever it's opened) calls `start`, and on any `errorText` deletes
  itself for good. That happened on the C3 on 2026-12-22 (most likely its service wasn't on the bus yet; what it
  answered isn't known), and Settings and Input opened LG's screens: with Home Chooser there nothing else takes them.
  So the service asks too (`look_at_hook()`, `home.c`), when a bind of Home+'s is there, the hook's service is
  installed and the mark isn't: a minute into the TV's start-up (its own script goes first), soon after Home+'s own
  start when that's later, and when the binds change. Three times in a start-up of the TV, a minute apart, counted in
  `/tmp/homeplus-inputhook-tries`, so Home+'s restarts don't begin anew; `homeplus-boots.log` keeps what `start`
  answered. Not where Homebrew Channel ran no scripts (failsafe mode, `boot_history_script_ran()`): what they load may be
  why the start-up before didn't finish. A key turned on in Settings asks whatever was tried, waits for the answer, and
  says when the hook didn't start; its bind stays. In `/api/home` a key's `available` needs the hook's service or its
  mark (its folder of binds outlives an uninstall) or Home+'s key filter, and `on` is false when neither takes the key,
  once Home+ has looked: till then the hook's own script may be about to load it. Restore LG Defaults turns both keys
  off whatever they're said to be. Preview: `HOMEPLUS_PREVIEW_SCENE=remote-hook`. On the C3 (2026-12-23, its script
  moved away for one start-up) Home+ asked 61 s in, once, and the hook was loaded 0.7 s later.
- Home+'s binds outlive a plain uninstall, so they're `exec` binds of scripts beside keybinds.json
  (`homeplus-home.sh`, `-settings.sh`, `-input.sh`, written by the service), which run the service's `homeplus-key` with the
  key's name and otherwise do the key's LG job: LG's home (Home+ itself first, if `appinfo.json` is there: its service may
  not be up), Quick Settings, the Input picker.
  They test a packaged file, not the folder: the app folder also holds the service's `api-token`, which
  isn't the package's. At start and whenever keybinds.json changes, the service upgrades the old
  forms (`home_upgrade_binds()`): a `launch` of Home+ on 773 (LG Input Hook's "Launch App"), 0.11's
  `sh settings-key.sh`, and the scripts up to 0.33 ran (`settings-key.sh` and `input-key.sh`, with curl, and luna-send for
  Home). Others' binds are never touched.
  `homeplus-key` (`service/src/homeplus_key.c`) needs the C library alone, as all it takes is time between the press and
  the screen: from the press to the service having it, 12 ms where the scripts took 22 (on a Mac; not measured on a TV).
  The TV's 1.5.1 hook runs both `launch` and `exec` binds through `/bin/sh` (popen), so `exec` costs nothing extra;
  current inputhookpp spawns luna-send directly for `launch`, and the shell adds ~1.5 ms (measured on the C3).
- Developer-installed web apps can't read other apps' files; icons are served by the service.
- Stremio's LG app (io.strem.tv 1.13.3) doesn't open titles from launch params (10+ formats
  tested, cold and warm). Its files are encrypted LG Store content; don't try to work around
  that. Continue Watching opens Stremio and the service shows a system toast
  (`com.webos.notification/createToast`) naming the title.
- Stremio Origin (`tv.stremioorigin.app`, github.com/stremio-origin/webos, native and GPL, from Homebrew Channel;
  the C3's Stremio since 2026-11, in place of io.strem.tv). Since 1.2.0 (upstream's answer to issue #129) it opens a
  title named at its launch, `{"contentTarget": "stremio:///detail/<type>/<id>[/<videoId>]"}` (in `parameters`), as
  its own Continue Watching card does (`launch_link_tick`, `app_open_item`: the stream it kept, from its place; else
  its best stream, else the page); a title not in its Continue Watching opens on its page (`app_open_external`). It
  acts once its Home is up, after Who's watching (two profiles or more) and Welcome. It matches the ids as text (no
  %-escapes; the link is split at "/" and under 400 characters), so a film goes without its video (its card may
  keep none). It reads the link from its first argument only: webOS brings a running app back without it, so
  `stremio_origin.c` closes a running one (`closeByAppId`) and launches it once `running` no longer lists it (8 s
  at most; on the C3, 2026-12-03, it was back in front with the title 1 to 2 s after the close began). OK on a card
  takes this route, paired or not; an app older than 1.2 reads no link, and OK goes through the receiver below,
  paired. Its version is the one in its own `appinfo.json` (`getAppInfo`'s `folderPath`): `getAppInfo`'s `version` is
  what webOS read at its install, so an app updated in place (its files copied over) still shows the old one there
  (1.1.1 for 1.2.1 on the C3, 2026-12-03). The link can't say "from the start". Its other launch parameter,
  `{"cast": 1}`, skips its trailer behind what plays (and Who's watching: so never with a link). Its phone remote can
  name a title too: a WebSocket receiver on 127.0.0.1:8765 while
  it runs, in the background too (`src/core/cast.c`, `castlink.c`; UDP 8766 answers discovery). It takes the LAN
  and 127.x, four clients at once, whose frames must be masked; it pings after 20 s of quiet and drops a client
  after 60 (10 for one that never upgraded). `{"t":"pair"}` puts a 4-digit code on a pill at the top of its screen,
  good for 2 minutes on that connection; the code sent back gets `{"t":"paired","token"}` (it keeps 8 tokens,
  newest first; 3 wrong codes lock pairing for 60 s). `{"t":"hello","token"}` gets `ready` (`denied`, and the
  connection closed, for a token it dropped), and `{"t":"playbest","title","meta":{type,id,vid,poster,background,
  logo,season,episode},"pos":<s>}` plays the title with the stream its best-stream rules pick (`player_cast_best`):
  the stream it kept for a title is only its own Continue Watching card's (`app_open_item`). It answers in `state`
  messages (`choosing`, `loading`, `playing`...), about once a second while a title plays. Each hello shows "Phone
  connected", and the last client gone "Phone disconnected", so `stremio_origin.c` keeps one connection while the
  app runs. Home+ pairs as a phone does: the owner presses Home and types the code in Home+ (`origin.c`), as Home+
  can't read another app's screen. On the C3 (2026-11-28) its code stayed up while it was behind Home+, the code
  typed on the row of keys paired them (the remote's number keys type it too), and a film resumed at its place
  (660 s asked; the app kept 675 s a few seconds in). Its "previews first" (Settings > Playback) holds a film until
  that share of its seek previews is made: 68 s there, with the first frame held; OK starts it at once.
  Home+ uses the receiver for Play From Beginning (hold OK), paired; unpaired, that offers to pair first.
- Jellyfin's LG app (`org.jellyfin.webos` 1.2.2) reads no launch parameters (it loads the server's jellyfin-web in
  an iframe), but it obeys its server, so OK on a card goes through that (`/api/resume`, `jellyfin_play_on_tv()`):
  `POST /Sessions/<id>/Playing?playCommand=PlayNow&itemIds=&startPositionTicks=` played about 2 s later, first time
  on every try (12.4.0), so it's sent once. A hidden app doesn't play: it holds the command until it's opened, so
  the app is opened first. Its session comes ~4.5 s after opening from closed, 1.4-1.8 s from the background,
  and stays controllable for 40-50 s after the app leaves the screen, so controllable doesn't mean in front.
  Its `Client` is "Jellyfin for WebOS" or "Jellyfin Web" depending on when it signed in, and playback is often
  reported on a second session that can't be controlled, with another `DeviceId` (the first ~40 characters match):
  this TV's sessions are `DeviceName` "LG Smart TV" at Home+'s own `RemoteEndPoint`, and a title has started when any
  of them has it as `NowPlayingItem` (by `Id`). Home+'s entry shows that address only once it has registered
  (`POST /Sessions/Capabilities`): right after sign-in the entry's address is null, and after a server restart
  there's no entry, whatever it reads. Design: `docs/plans/2026-10-30-top-shelf-resume-design.md`.
- Emby (`emby.c`) was tried with a real server (4.10.3.0, Docker's `emby/embyserver`, 2026-12-11), not with its LG
  app, which nobody here has: its id isn't known, so an app with "emby" in its id or its name is taken for it. OK on
  a card opens the app and no more: the server takes Jellyfin's `POST /Sessions/<id>/Playing` too, but which of its
  sessions is this TV's isn't known either. On that server `/Users/<id>/Items/Resume` is empty without
  `mediaTypes=Video`, and lists the next episodes as well; `/Shows/NextUp` is empty unless `LegacyNextUp=true`.
  Home+ asks both, for a server that keeps them apart. A wrong password or an unknown user is a 401, no user name a
  400. Design: `docs/plans/2026-12-11-emby-design.md`.
- Stremio's streaming server is a webOS service of its own (`io.strem.tv.server`, ~30 MB) that keeps
  running after Stremio closes, and webOS's memory manager closes apps, not services: `stremio_server.c`
  stops it once Stremio has been closed for 10 s (Stremio starts it again when it opens).
- webOS runs apps nobody opened (preloaded, or started again in the background after a close), so
  `applicationManager/running` isn't Recents. The service lists only running apps that have been in
  front (`lastUsed`, kept in `/tmp/homeplus-recents.json`); closing or quitting forgets an app.
- LG's Settings app (`com.palm.app.settings`) opens on Picture without params and has no network
  page. Network is `com.webos.app.firstuse-overlay` with `{"target":"network"}` (what LG's Quick
  Settings use); Settings pages are `{"target":"picture"|"sound"|"general"|...}`.
- The remote's Settings key is lginputhook code 139. Its actions are pass, ignore, replace, exec
  (`/bin/sh`, root) and launch; none is conditional and exec/launch swallow the key. LG's Quick
  Settings open with `systemUIManager/launch {"appId":"com.webos.app.quicksettings"}`.
- The Input key is code 241 (KEY_VIDEO_NEXT; seen on the C3's Magic Remote). Without a bind LG's
  compositor opens its Input picker, `systemUIManager/launch {"appId":"com.webos.app.quickinputpicker"}`.
  Bound (Settings -> Remote -> Input Button), it opens the Control Center on its inputs alone, in Home+
  (the `inputs` event) or over the app in front (the overlay with `{list: "inputs"}`); pressed again
  over an open panel, the service asks that panel (`{again: "input"}`) rather than open a new one, so
  its frames go on.
- A device behind an AV receiver isn't in eim's `getAllInputStatus` as an entry of its own but in its port's `subList`
  (`id` "SIMPLINK", CEC `depth` 2 or more, `osdName`, `uniqueId`, `physicalAddress` as a number; on an
  LG G4 with webOS 10.3.1 `cecPower` too: its owner's reports, issue 126 and PR 125). The C3 (webOS 9.2.1) gives no
  `cecPower`, so nothing there says that a device is off. The Control
  Center lists them after their port, but one whose `cecPower` is "Off" (so on the C3 one that's off is listed too,
  as in LG's Input picker), with the id `<port's app>#<uniqueId>#<physicalAddress, hex>`, which
  goes through both panels as an app's id does; `control.c` makes LG's own launch of it: the
  port's app with `{"id": "uniqueId", "value": "<uniqueId>", "PhysicalAddress": "<hex>"}`. Tried on the C3 on
  2026-12-21 with a PlayStation 5 behind a soundbar on HDMI 2: listed over YouTube and in Home+, and OK on it switched
  to it from both, waking it the first time. Its port's row names it too while it's on ("HW-Q990F · PS5", from the
  HDMI signal's label). Not tried there: OK on a port's own row or on Live TV.
- In Home+ either key opens the Control Center from the clock (`settings_key()`, `input_key()`, `cc.c`, on the
  service's `controlCenter` and `inputs` events), and closed, the clock has the focus. Below the first row the home
  screen has scrolled the clock away (till 0.31.0 the focus was left on it there: on nothing on screen, Up doing
  nothing and Down going to the first row), so there the tile the key was pressed on has the focus again, however
  the Control Center closes (`S.cc.from_row`, taken in `cc_close()`); while it's open that tile is the one marked
  (`top_down_tile()`). The preview's key script presses the two keys as `S` and `I`, and
  `HOMEPLUS_PREVIEW_SCENE=settings-key` renders the five scenes alone. Tried on the C3 on 2026-12-19 (the launcher
  alone, put in place of the one installed; the two keys through `POST /api/key`, where the key filter sends them,
  the arrows and Back as the remote's own key events): from the second row, the Control Center closed with Back,
  with the key again and with Up out of the panel, and the Input key's list closed with Back, each left the tile
  in focus and the screen as it was before the key (the captures before and after the same, pixel for pixel),
  where the launcher before left no tile in focus and Up did nothing; on the first row the key closed to the clock
  as before. Not tried there: a control that closes the panel, the pointer.
- What LG's compositor itself draws, and switches for it, are in its config
  (`/etc/configd/layers/base/com.webos.surfacemanager.json`, read live with
  `com.webos.service.config/getConfigs`): its system UIs (Quick Settings, the Input picker, the on-screen
  remote, "nudge" banners) and `volumeOSD` (its volume bar), `disableSourcePicker`, `disableQuickSettings`.
  Its key handlers are `/usr/lib/qt5/qml/KeyFilters/appLaunch.js` and `systemUi.js`.
- `listApps` gives `removable` and `systemApp`. LG's home deletes store apps with
  `applicationManager/removeLaunchPoint {"launchPointId":"<id>_default"}`; dev apps use
  `appInstallService/dev/remove`.
- Picture mode is `settingsservice` `picture`/`pictureMode`, read and set without a `dimension` for
  the current input and range; `getSystemSettingDesc` lists the modes (`active && visible`).
- The sleep timer that turns the TV off is `com.webos.service.tvReservationAgent`
  `timer/sleep/add {"sleepTimeMinute":N}` (0 = off) and `timer/sleep/getRemainTime`; the
  `time/sleepTimer` setting doesn't start it. With the output on the TV's speakers, webOS reports no
  ARC device (a soundbar asleep, `arcDevice: false`), so Sound always offers HDMI ARC;
  `sound/eArcSupport` says whether it's eARC.
- Apps' own recommendations are what each publishes for LG's home (`com.webos.service.applicationmanager/
  getAllContents`, a row per launch point, `<appId>_default`). Home+ takes them only from an app whose
  `deeplinkingParams` is `{"contentTarget":"$CONTENTID"}`. YouTube's (24.0.4 on the C3) is, so its row shows as
  "Recommended on YouTube": 5 videos whose pictures are LG's (`eic.imagesvc.lgtvcommon.com/homeprv/
  youtube.leanback.v4/IT/1/...`), one `parentCsn` in every link (`v=<id>&launch=launcher&...`), music videos for
  Italy, the store country, on 2026-11-28: they look like a list for the country, not the owner's. The owner's
  own feed can't be had: YouTube's API deprecated `activities.list`'s `home` (it gives what a signed-out visitor
  sees), and its TV app's private API is out. The owner's subscriptions can (`youtube.c`): the Data API v3 with a
  Google Cloud project and "TVs and Limited Input devices" client of the owner's own (pasted on the keys page; the
  console shows a new client's secret only once), signed in with Google's device flow, `youtube.readonly`. A
  project left in Testing gets refresh tokens that die after 7 days: it must be published (unverified is fine for
  one person, past Google's warning). Every call costs 1 unit of 10,000 a day: subscriptions.list (50 a page),
  one or two playlistItems.list per channel (`UULF`, then `UU`), videos.list (50 ids a call), so a list is kept 30
  minutes at least, longer as the last one cost more (7,000 units a day at most). A channel's `UULF` + id list is
  its Videos tab (no Shorts, no live), undocumented: where it's missing, `UU` + id (all uploads) less anything up
  to 3 minutes. A video opens as the row's links do, `deeplinkingParams` `{target: '$CONTENTID', value: 'v=<id>'}`
  (their `v=<id>` without the rest), which on the C3 opens YouTube at that video.

## Open items
- Confirm the colour keys on a remote that has them.
- Whether LG's Input picker comes up after a rebuild as Quick Settings does (the guard closes either; only Quick
  Settings was seen), and whether Home Chooser changes the list at each start-up.

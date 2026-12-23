# How Home+ works

One package, `com.github.pbalazaar.homeplus`, holds three things:
- **The launcher** (`native/`): C with SDL2 and OpenGL ES 2, using the TV's own libraries. Our renderer ([`native/src/render.c`](../native/src/render.c)) draws the glass, shapes and shadows with shaders. A frame is a few dozen quads, and glass works on a half-resolution copy of the screen. Animations are springs, and nothing is redrawn while nothing moves.
- **The service** (`service/`): a native webOS service in C, one program (`homeplus-service`) using the TV's luna, GLib and zlib libraries, with OpenSSL linked into it. It runs as root once the Homebrew Channel elevates it. It lists, opens and closes apps and serves their icons. It also talks to Stremio, Trakt, Jellyfin, Plex, Emby and YouTube, and handles the Home button.
- **The boot script** (`init.d/`): makes the Homebrew Channel re-elevate and start the service at every boot. The service links it into the Homebrew Channel's `/var/lib/webosbrew/init.d/`: a link, not a copy, so it goes with the package.

The launcher talks to the service over a local HTTP API on `127.0.0.1:47823`. It uses the webOS luna bus only to start the service and to ask the Homebrew Channel for root.

| Endpoint | What it does |
|---|---|
| `GET /api/status` | Version, whether the service is root, setup state, active language (no token needed) |
| `POST /api/restart` | Once the launcher has had the Homebrew Channel elevate the service: it exits, so its next start runs as root (no token needed; refused once it's root) |
| `GET /api/events` | A long poll for the launcher: `keys` (the keys page saved one, or signed in to Emby), `wake` (Home+ came to the front), `featured` (YouTube's Top Shelf changed, or what apps with no artwork show), `wallpaper` (a picture was saved or removed), `apps` (with the inputs' row on, an input was plugged in or out, or its device renamed: eim's `getAllInputStatus`, subscribed), `language` (the language changed), `prefs` (TV Audio Guidance changed), or none after 15 s |
| `GET /api/apps` | App list, and where the wallpaper is (`wallpaper`: its path, or `""`). With prefs `inputsRow` `true`, Live TV and the inputs with something plugged in come first (without it, none: the list is as before the row), with `input: true`, `title` (what's plugged in, by its own name, else LG's name for the port, which a port with devices behind it always has; `device` stays empty; a device behind another on the port, CEC depth 2 or more, a player behind an AV receiver, unless the TV says it's off (webOS 9 doesn't say), is an entry of its own after the port's, id `<port's app>#<CEC uniqueId>#<physical address in hex>`, which `POST /api/launch` opens as LG's own launch point for that device does: the port's app with `{"id": "uniqueId", "value": "<uniqueId>", "PhysicalAddress": "<hex>"}`), `active` (the one in front last) and `listed` (webOS lists it as an app to show: an HDMI input is a tile while the inputs' row is off) and `place` (where in the list that app is while nothing's plugged in, or -1). eim is waited for 2 s at most: a later answer is kept for the next request, which the event `apps` asks for, unless the inputs have changed since eim was asked |
| `POST /api/launch` | Open an app |
| `POST /api/resume` | Play a Jellyfin title in its app, or a Stremio one in Stremio Origin: `{"app", "source": "jellyfin"` or `"stremio", "id", "fromStart"}`. Opens the app and answers as `/api/launch` does; the server, or Stremio Origin's receiver (from the start, with `{"cast": 1}`), is told what to play after that. Stremio Origin 1.2+ opens a title from its place by its launch link (`{"contentTarget"}`): a running one is closed first, and `{"superseded": true}` answers an OK that another OK, or another app, came after |
| `GET /api/stremio-origin/status`, `POST .../pair`, `.../code`, `.../cancel`, `.../forget` | Pairing with Stremio Origin: `{paired, pairing, asking}` (pairing: its code is on its screen; asking: it's still being reached); pair opens it and has it show a code; `{"code"}` is the code typed (`{"paired": true}`, or `{"error": "wrong"}`, `"locked"`, `"expired"`); cancel takes the code off its screen; forget unpairs |
| `GET` / `POST /api/layout` | Tile order and hidden apps |
| `GET /api/continue` | Continue Watching from Stremio and Trakt, or with `?source=jellyfin`, `plex` or `emby` |
| `GET /api/featured?app=<id>` | An app's Top Shelf: new videos from your YouTube subscriptions, the app's own recommendations, or what's popular on it (TMDB). An app with no artwork gets what's trending, unless there's a wallpaper to show behind it (pref `appsWithoutArtwork`) |
| `GET` / `POST /api/control` | The Control Center: network, sound output, sleep timer and inputs (a device behind an AV receiver is one of its own, unless the TV says it's off, `<port's app>#<CEC uniqueId>#<physical address in hex>`, which `/api/launch` opens too); `{action, value}` acts |
| `POST /api/overlay` | The Control Center over other apps (`service/src/overlay.c`) asks for what it can't do itself: `{"event": "open", "target": "network"}`, or a menu, Settings page or guided page for Home+ to open (`"recents"`, `"accessibility"`, `"settings"`, `"general"`, `"accounts"`, `"about"`, `"display"`, `"homeButton"`, `"remoteGuide"`, `"remoteAdvanced"`, `"presets"`, `"textDisplay"`, `"focusSettings"`, `"motionSettings"`, `"remoteControls"`, `"audioHints"`); `{"event": "open", "app"}` (an app it offered); `{"event": "recents"}` (the apps for its Recents, each icon a `file://` path); `{"event": "opened"}`, `{"event": "closed"}`, `{"event": "failed"}`, `{"event": "frame"}` |
| `POST /api/settings` | Settings over other apps (`service/src/settings.c`): the launcher's pages as data, for the panel to draw; `{"row", "dir"}` changes a row first; `frame`: where the open panel's frames are, as they can start with it open |
| `GET /api/<account>/status`, `POST .../link`, `POST .../disconnect` | Accounts (`stremio`, `trakt`, `jellyfin`, `plex`, `emby`, `youtube`): state, a sign-in code (Emby has none: the keys page signs in to it), signing out |
| `POST /api/jellyfin/server` | A Jellyfin server's address, for one Home+ can't find |
| `GET /api/system` | LG's settings apps |
| `GET /api/running`, `POST /api/close` | Recents, and closing apps |
| `POST /api/remove` | Deletes an app from the TV (`{"id": ...}`) |
| `GET` / `POST /api/home` | Home button mode (`chooser` while Home Chooser is installed; `{"chooser":true}` asks it for Home+), startup and key toggles (`settingsKey`, `inputKey`: `available` where something can take the key, `on` while it's Home+'s, so not while the LG Input Hook that would take it isn't running), `trialAvailable` and reversible 60-second Home button checks (`trial`: `"start"`, `"keep"`, `"restore"`, `"extend"`, keyed by `trialId` with remaining `trialSeconds`); `onboarded` marks the welcome steps done |
| `GET /api/keys`, `POST .../open`, `POST .../close`, `GET .../qr` | The keys page for TMDB, Trakt and YouTube, on the local network: whether it's open, its link, its QR code. Opened with `{"for": "emby"}`, it's Emby's sign-in; with `{"for": "wallpaper"}`, a page that takes a picture: the phone's browser cuts it to the TV's shape and shrinks it, and posts a JPEG of 1920×1080 at most |
| `GET` / `POST /api/wallpaper` | The picture shown behind apps with no artwork, and behind the apps below the first row (`service/src/wallpaper.c`): `{set, path}`; `POST {"remove": true}` removes it. It's one file, `wallpaper.jpg` beside `config.json` |
| `GET /api/about/qr/project`, `.../report`, `.../translation` | QR codes (`service/src/about.c`): Home+'s page on GitHub, the compatibility report's form (version filled in), and the translation correction form (active language and version filled in). Those three addresses only: nothing a caller sends is encoded |
| `POST /api/key` | The Settings or Input key, from Home+'s key filter in LG's compositor, with the filter's own token (`key-token`, beside `config.json`) |
| `GET` / `POST /api/prefs` | `sounds`, `dimMinutes`, `offMinutes`, `pixelShift`, `calmColours`, `clock24`, `shelfTurns`, `topShelfDetails`, `inputsRow` (the inputs' row above the apps; off unless `true`), `iconLook`, `iconTint`, `ccBlurVideo`, `hiddenRecommendations` (the apps whose own recommendations are hidden), `appsWithoutArtwork` (`"wallpaper"` or `"trending"`: what apps with no artwork show, with a wallpaper and a TMDB key), `reduceMotion`, `reduceTransparency`, `largeText`, `columns`, `highContrast`, `strongFocus`, `showNames`, `holdMs`, `slowRepeat`, `pointerSpeed`, `pointerOff`, `hideHints`, `spoken`, `accessibilityPreset` |
| `POST /api/speak` | Optional spoken guidance (`{"text": "..."}`): forwards settled focus announcements to webOS `com.webos.service.tts/speak` when `spoken` is enabled |
| `GET` / `POST /api/language` | The language in use (`language`), what's picked (`choice`: `"auto"` or a tag), the TV's menu language (`tv`), the languages available (`languages`), and an optional one-time draft `offer` (`{tag, name}`); `POST {"language": ...}` sets the pick, `POST {"offered": true}` marks the draft offer answered |
| `POST /api/log` | A line from the launcher for the service's log (`/tmp/homeplus-service.log`) |
| `POST /api/uninstall` | Remove Home+ |
| `GET /icon/<id>`, `/art/<id>`, `/img/<key>`, `/wallpaper/<version>` | App icons, app artwork, artwork and QR codes from the accounts, and the wallpaper (under its current version only: another picture is another address) |

```
native/     the launcher (C, SDL2 + OpenGL ES 2)
service/    the service (C)
init.d/     the boot script
docker/     the build environment
tools/      build.mjs (packages the .ipk), install.sh, build-release.sh, docker-build.sh, make-glyphs.sh, make-remote-art.py, native-preview/
preview/    screenshots from tools/native-preview
docs/       design notes
```

[`CLAUDE.md`](../CLAUDE.md) holds development notes, including the webOS quirks found along the way. Who makes Home+, and how: [How Home+ is built and tested](../README.md#how-home-is-built-and-tested).

#!/bin/sh
# Renders native Home+ screenshots into preview/native-*.png using the harness.
# HOMEPLUS_PREVIEW_SCENE=inputs|updates|remote|remote-default|remote-startup|remote-chooser|remote-hook|webos-4|pointer-entry|about|language|large-text|wallpaper|settings-key|watching|people
#   runs just that workflow.
# HOMEPLUS_PREVIEW_DEFAULT_HOME=supported|unsupported|failure models default-home support.
# HOMEPLUS_PREVIEW_OUT: another folder for them (tools/test.sh uses a fresh one).
# HOMEPLUS_PREVIEW_LANGUAGE=<tag>: the screens in that language, into a folder that isn't preview/. qps is the
#   test language (tools/locales.mjs pseudo): every text of Home+'s in brackets, accented, and a third longer.
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${HOMEPLUS_PREVIEW_OUT:-$ROOT/preview}
OUT=$(mkdir -p "$OUT" && cd "$OUT" && pwd)
ASSETS=${TMPDIR:-/tmp}/homeplus-native-preview
# the service writes its API token here and the launcher reads it (on the TV: the app folder)
export HOMEPLUS_TOKEN_FILE=${TMPDIR:-/tmp}/homeplus-api-token
# ...and the language in use, which the launcher reads as it starts
export HOMEPLUS_LANGUAGE_FILE=${TMPDIR:-/tmp}/homeplus-language
# ...and its config goes here, so no root is needed
export HOMEPLUS_CONFIG_DIR=${TMPDIR:-/tmp}/homeplus-preview-config
export HOMEPLUS_LOCALES_DIR="$ROOT/native/assets/locales"
if [ -n "${HOMEPLUS_PREVIEW_LANGUAGE:-}" ]; then # the harness puts it in config.json; both read its file from here
  if [ "$OUT" = "$ROOT/preview" ]; then
    echo "HOMEPLUS_PREVIEW_LANGUAGE: preview/ keeps the English pictures. Name another folder with HOMEPLUS_PREVIEW_OUT." >&2; exit 1
  fi
  if [ "$HOMEPLUS_PREVIEW_LANGUAGE" = qps ]; then # made here: it's no language to ship
    export HOMEPLUS_LOCALES_DIR=${TMPDIR:-/tmp}/homeplus-preview-locales
    node "$ROOT/tools/locales.mjs" pseudo "$HOMEPLUS_LOCALES_DIR" >/dev/null
  fi
fi
# the launcher notes here each text it draws with a limit (gfx.c: note_place); of a whole run in English, the
# notes of Home+'s own texts become the list of where they're drawn (the end of this file)
export HOMEPLUS_TEXT_PLACES=${HOMEPLUS_TEXT_PLACES:-${TMPDIR:-/tmp}/homeplus-text-places}
: > "$HOMEPLUS_TEXT_PLACES"
python3 "$HERE/make-assets.py" "$ASSETS" "$ROOT/native/assets/fonts/Inter-Bold.ttf" > "$ASSETS.apps" && mv "$ASSETS.apps" "$ASSETS/apps.txt"
make -s -C "$ROOT/native"
make -s -C "$ROOT/service"
service() { # start the harness service with the given environment
  [ -n "${SVC:-}" ] && kill $SVC 2>/dev/null && sleep 0.5
  env "$@" node "$HERE/harness.js" "$ASSETS" "$ROOT/service" & SVC=$!
  sleep 1
}
chooser() { # the harness service, with Home Chooser installed beside Home+ on a webOS 9 TV
  APPS=${TMPDIR:-/tmp}/homeplus-preview-apps
  mkdir -p "$APPS/org.webosbrew.homechooser" "$APPS/com.github.pbalazaar.homeplus"
  echo '{"id":"org.webosbrew.homechooser","title":"Home Chooser"}' > "$APPS/org.webosbrew.homechooser/appinfo.json"
  echo 'Rockhopper release 9.2.1-1 (preview)' > "$APPS/starfish-release"
  service "$@" HOMEPLUS_APP_DIR="$APPS/com.github.pbalazaar.homeplus" HOMEPLUS_STARFISH_RELEASE="$APPS/starfish-release"
}
no_hook() { # the harness service, with LG Input Hook installed and not starting, Home+'s binds for the Settings and Input keys in it
  HOOK="$ASSETS/lginputhook"
  mkdir -p "$HOOK"
  echo "{\"139\":{\"action\":\"exec\",\"command\":\"sh $HOOK/homeplus-settings.sh\"},\"241\":{\"action\":\"exec\",\"command\":\"sh $HOOK/homeplus-input.sh\"}}" > "$HOOK/keybinds.json"
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_HOOK=broken HOMEPLUS_INPUTHOOK_BINDS="$HOOK/keybinds.json"
}
webos_4() { # the harness service on a webOS 4.0 TV, whose compositor has a list of key filters as any other's
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_WEBOS4=1 HOMEPLUS_PREVIEW_SUBSCRIPTIONS='{"getConfigs":[[0,{"returnValue":true,"subscribed":true,"configs":{"com.webos.surfacemanager.keyFilters":[{"handler":"handleSystemKeys","file":"/usr/lib/qt5/qml/KeyFilters/systemUi.js"}]}}]]}'
}
trap 'kill ${PHONE:-} ${ASKS:-} 2>/dev/null || true; kill $SVC 2>/dev/null; rm -rf "$HOMEPLUS_CONFIG_DIR" "${TMPDIR:-/tmp}/homeplus-preview-apps" "${TMPDIR:-/tmp}/homeplus-preview-locales" "${TMPDIR:-/tmp}/homeplus-preview-draft"' EXIT
service HOMEPLUS_PREVIEW=1
# Prefer a real GLES2 renderer (Mesa under Xvfb) so the glass effects show, like on the TV.
if command -v xvfb-run >/dev/null; then
  RUN="xvfb-run -a -s '-screen 0 1920x1080x24'"; DRIVER="SDL_VIDEODRIVER=x11 SDL_RENDER_DRIVER=opengles2"
else
  RUN=""; DRIVER="SDL_VIDEODRIVER=dummy SDL_RENDER_DRIVER=software"
fi
shot() { # name keys ms [pointer points]
  LOG=${TMPDIR:-/tmp}/homeplus-preview-$1.log # the launcher's own output, shown if it fails
  if ! eval "$RUN env $DRIVER HOMEPLUS_SCREENSHOT='$OUT/native-$1.png' HOMEPLUS_KEYS='$2' HOMEPLUS_SCREENSHOT_MS='$3' HOMEPLUS_POINTS='${4:-}' '$ROOT/native/build/host/homeplus'" >"$LOG" 2>&1; then
    tail -20 "$LOG" >&2; echo "native-$1: the launcher failed" >&2; exit 1
  fi
  echo "saved $OUT/native-$1.png"
}
rest() { # name keys: run as on the TV for 32 s; in the last 10, the loop sleeps (a carousel turns once or twice): it
         # wakes 40 times a second at most (not a busy loop), and draws three quarters of the time at most: a loop that
         # never stops drawing draws all of it, however slowly this machine draws (a turn, on one slow CPU, under half)
  LOG=${TMPDIR:-/tmp}/homeplus-preview-rest-$1.log
  eval "$RUN env $DRIVER HOMEPLUS_REST_REPORT_MS=32000 HOMEPLUS_KEYS='$2' '$ROOT/native/build/host/homeplus'" >"$LOG" 2>&1 || true
  r=$(grep '^at rest:' "$LOG" || echo 'no report')
  wakes=$(echo "$r" | sed -n 's/^at rest: \([0-9.]*\) wakes.*/\1/p')
  drawing=$(echo "$r" | sed -n 's/.* drawing \([0-9]*\)% .*/\1/p')
  if [ -z "$wakes" ] || [ -z "$drawing" ] || awk -v w="$wakes" -v d="$drawing" 'BEGIN { exit !(w > 40 || d > 75) }'; then
    tail -5 "$LOG" >&2; echo "rest-$1: $r" >&2; exit 1
  fi
  echo "rest-$1: $r"
}
# Focused Remote workflow: the real launcher changes settings through the harness's service.
# "remote" also works against the unchanged baseline source for before/after screenshots.
pointer_case() { # scene, expected app, keys, points
  : > "$OUT/$1.jsonl"
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_LUNA_LOG="$OUT/$1.jsonl"
  shot "$1" "$3" 5500 "$4"
  node - "$OUT/$1.jsonl" "$2" <<'JS'
const fs = require('fs'), assert = require('assert');
const rows = fs.readFileSync(process.argv[2], 'utf8').trim().split('\n').map((l) => JSON.parse(l));
const apps = rows.filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params.id);
assert.deepStrictEqual(apps, [process.argv[3]], 'the real launcher must open the intended app');
JS
}
phone() { # a phone, for the shot that follows: once the page for a wallpaper is open, it sends the picture $1 there, as
          # the page's script does (wallpaper.c), or the album's share link $1, as a form is; "wait $PHONE" says whether
          # the page took it
  node - "$1" <<'JS' &
const fs = require('fs'), http = require('http'), { URL } = require('url');
const token = () => { try { return fs.readFileSync(process.env.HOMEPLUS_TOKEN_FILE, 'utf8').trim(); } catch (e) { return ''; } };
const page = () => new Promise((resolve) => {
  http.get({ host: '127.0.0.1', port: Number(process.env.HOMEPLUS_PORT) || 47823, path: '/api/keys', headers: { 'x-homeplus-token': token() } }, (res) => {
    let body = '';
    res.on('data', (c) => { body += c; });
    res.on('end', () => { try { resolve(JSON.parse(body)); } catch (e) { resolve({}); } });
  }).on('error', () => resolve({}));
});
(async () => {
  for (let i = 0; i < 300; i++) { /* (30 s: a shot is over by then) */
    const s = await page();
    if (s.open && s.url) {
      const what = process.argv[2], link = /^http/.test(what), at = new URL(s.url);
      const body = link ? Buffer.from(new URLSearchParams({ immichLink: what }).toString()) : fs.readFileSync(what);
      const req = http.request({ host: '127.0.0.1', port: at.port, path: at.pathname, method: 'POST',
        headers: { 'Content-Type': link ? 'application/x-www-form-urlencoded' : 'image/jpeg', 'Content-Length': body.length } }, (res) => {
        let said = '';
        res.on('data', (c) => { said += c; });
        res.on('end', () => process.exit(res.statusCode === 200 && (!link || said.includes('<p class="ok">')) ? 0 : 1));
      });
      req.on('error', () => process.exit(1));
      return req.end(body);
    }
    await new Promise((r) => setTimeout(r, 100));
  }
  process.exit(1);
})();
JS
  PHONE=$!
}
asks() { # another app's Settings, for the shot that follows: 2.5 s from now they ask Home+ for its page $1, as OK does
         # on a row there that needs Home+'s own screen (the overlay's "open"); "wait $ASKS" says whether the service took it
  node - "$1" <<'JS' &
const fs = require('fs'), http = require('http');
setTimeout(() => {
  const body = JSON.stringify({ event: 'open', target: process.argv[2] });
  const req = http.request({ host: '127.0.0.1', port: Number(process.env.HOMEPLUS_PORT) || 47823, path: '/api/overlay', method: 'POST',
    headers: { 'x-homeplus-token': fs.readFileSync(process.env.HOMEPLUS_TOKEN_FILE, 'utf8').trim(),
      'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) } }, (res) => {
    res.resume();
    res.on('end', () => process.exit(res.statusCode === 200 ? 0 : 1));
  });
  req.on('error', () => process.exit(1));
  req.end(body);
}, 2500);
JS
  ASKS=$!
}
inputs_row() { # the inputs' row above the dock: at rest, an input in focus (Up from the dock), the Top Shelf over it
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_INPUTS=1
  shot inputs "" 2500
  shot inputs-focus "UR" 3000
  shot inputs-stremio "RR" 3000
  shot inputs-stremio-browse "RRUU" 3500
  shot inputs-settings "UUODDDDRODODDDDDDD" 6000
  shot inputs-grid-settings "UUODDDDRODODDDDDDDR" 6500
  shot inputs-grid "DDD" 3500
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_INPUTS=1 HOMEPLUS_PREVIEW_PREFS='{"inputsGrid":true,"showNames":true}'
  shot inputs-both "DDDR" 3500
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_INPUTS=1 HOMEPLUS_PREVIEW_PREFS='{"reduceTransparency":true}'
  shot inputs-reduce-transparency "U" 3000
  # what's popular on Netflix (a synopsis, Full details) above the row; and Larger Text, names, a strong focus
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_INPUTS=1 HOMEPLUS_PREVIEW_TMDB=1
  shot inputs-popular "" 3500
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_INPUTS=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2,"showNames":true,"strongFocus":true,"columns":5}'
  shot inputs-large "UR" 3000
}
album_wallpaper() { # the wallpaper from an Immich album: a phone sends its share link while the QR code is on show; then
                    # New Picture's row, stepped with Right; its sheet, and Next Picture there; the home screen with that
                    # photo; Next Picture with the album's server gone; and the sheet in Extra Large, whose words need
                    # the most room
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_IMMICH=1 HOMEPLUS_KEYS_HOST=192.168.1.23
  phone "http://127.0.0.1:47906/share/preview"
  shot wallpaper-album-saved "UODDDDRODODDDDDDO" 6400
  wait $PHONE || { echo "wallpaper-album-saved: the page didn't take the album's link" >&2; exit 1; }
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_IMMICH=1 HOMEPLUS_PREVIEW_WALLPAPER=1
  shot wallpaper-album-every "UODDDDRODODDDDDDDR" 6400
  node -e 'const p = require(process.argv[1]).prefs; if (p.wallpaperMinutes !== 15) process.exit(1)' "$HOMEPLUS_CONFIG_DIR/config.json"
  shot wallpaper-album-sheet "UODDDDRODODDDDDDO" 6400
  shot wallpaper-album-next "UODDDDRODODDDDDDOO" 7000
  cmp "$ASSETS/album-coast.jpg" "$HOMEPLUS_CONFIG_DIR/wallpaper.jpg"
  shot wallpaper-album "" 3000
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_IMMICH=away HOMEPLUS_PREVIEW_WALLPAPER=1
  shot wallpaper-album-away "UODDDDRODODDDDDDOO" 7000
  cmp "$ASSETS/wallpaper.jpg" "$HOMEPLUS_CONFIG_DIR/wallpaper.jpg"
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_IMMICH=1 HOMEPLUS_PREVIEW_WALLPAPER=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2}'
  shot wallpaper-album-xl "UODDDDRODODDDDDDO" 6400
}
watching() { # every account's Continue Watching as one row, from the Control Center's last tab; with nobody signed in; Extra Large
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1
  shot watching-tab "......UUO..UR" 5200
  shot watching-row "......UUO..URD" 5400
  shot watching "......UUO..URO" 6200
  shot watching-next "......UUO..URO....RR" 7200
  shot watching-ok "......UUO..URO....O" 6400
  shot watching-back "......UUO..URO....B" 6800
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2}'
  shot watching-xl "......UUO..URO" 6200
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=signin
  shot watching-nobody "......UO..URO" 6200
}
people() { # family profiles: the picture in the top bar, the Control Center's tab, a switch, "Who's Watching?" as the TV comes
           # on, the household in Settings; Extra Large, strong focus, High Contrast
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PEOPLE=1
  shot people-home "" 2500
  shot people-clock "......UU" 4200
  shot people-controls "......UUO" 4600
  shot people-tabs "......UUO..UL" 5200
  shot people-tab "......UUO..ULDD" 5600
  shot people-accounts "UUODDDDRODDDDDO" 5600
  shot people-list "UUODDDDRODDDDDOO" 6000
  shot people-person "UUODDDDRODDDDDOODO" 6600
  shot people-remove "UUODDDDRODDDDDOODODDDO" 7400
  shot people-name "UUODDDDRODDDDDOODODO" 7400
  shot people-switch "......UUO..ULDDO" 6000
  WAKES='{"getPowerState":[[100,{"state":"Active"}],[300,{"state":"Active Standby"}],[600,{"state":"Active"}]]}'
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PEOPLE=1 HOMEPLUS_PREVIEW_SUBSCRIPTIONS="$WAKES"
  shot people-who "......R" 4600
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PEOPLE=1 HOMEPLUS_PREVIEW_SUBSCRIPTIONS="$WAKES"
  shot people-who-ok "......RO" 5000
  shot people-who-home "" 2500
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PEOPLE=1 HOMEPLUS_PREVIEW_SUBSCRIPTIONS="$WAKES" HOMEPLUS_PREVIEW_PREFS='{"largeText":2,"strongFocus":true}'
  shot people-who-xl "......R" 4600
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PEOPLE=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2,"strongFocus":true}'
  shot people-tab-xl "......UUO..ULDD" 5600
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PEOPLE=1 HOMEPLUS_PREVIEW_PREFS='{"highContrast":true}'
  shot people-tabs-contrast "......UUO..UL" 5200
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1
  shot people-one "......UUO..UL" 5200
  shot people-first "UUODDDDRODDDDDODDDDDD" 7400
}
case "${HOMEPLUS_PREVIEW_SCENE:-}" in
  people) people; exit 0 ;;
  watching) watching; exit 0 ;;
  inputs) inputs_row; exit 0 ;;
  updates)
    UPDATE_LOG="$OUT/update-actions.jsonl"
    LUNA_LOG="$OUT/update-luna.jsonl"
    : > "$UPDATE_LOG"
    : > "$LUNA_LOG"
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_UPDATES=ready HOMEPLUS_PREVIEW_UPDATE_LOG="$UPDATE_LOG" HOMEPLUS_PREVIEW_LUNA_LOG="$LUNA_LOG"
    shot updates-about "UODDDDRODDDDDDDO" 5600
    shot updates-ready "UODDDDRODDDDDDDOO" 6500
    shot updates-channel "UODDDDRODDDDDDDOO.......O" 7600
    node - "$UPDATE_LOG" "$LUNA_LOG" <<'JS'
const fs = require('fs'), assert = require('assert');
const lines = (file) => fs.readFileSync(file, 'utf8').trim().split('\n').filter(Boolean).map((l) => JSON.parse(l));
const opened = lines(process.argv[3]).filter((l) => l.uri === 'luna://com.webos.applicationManager/launch').map((l) => l.params.id);
assert.deepStrictEqual(opened, ['org.webosbrew.hbchannel'], 'OK on the notice must open the Homebrew Channel');
assert(!lines(process.argv[2]).some((a) => a.action === 'keep'), 'opening the Homebrew Channel must not keep the release');
JS
    shot updates-kept "UODDDDRODDDDDDDOO.......B" 7600
    node - "$HOMEPLUS_CONFIG_DIR/config.json" "$UPDATE_LOG" <<'JS'
const fs = require('fs'), assert = require('assert');
assert.strictEqual(JSON.parse(fs.readFileSync(process.argv[2])).updates.ignoredVersion, '99.0.0');
const acts = fs.readFileSync(process.argv[3], 'utf8').trim().split('\n').map(JSON.parse);
assert(acts.some(a => a.action === 'check'), 'native About must request a real check');
assert(acts.some(a => a.action === 'keep' && a.version === '99.0.0'), 'Back must persist the displayed version');
assert(!acts.some(a => a.action === 'install'), 'release notices must never request installation');
JS
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_KEEP_CONFIG=1 HOMEPLUS_PREVIEW_UPDATES=ready HOMEPLUS_PREVIEW_UPDATE_STARTUP=20
    shot updates-suppressed "" 3200
    # The same release, this time an automatic notice with both stores installed.
    node - "$ASSETS/apps.txt" "$HOMEPLUS_CONFIG_DIR/config.json" <<'JS'
const fs = require('fs');
fs.writeFileSync(process.argv[2], fs.readFileSync(process.argv[2], 'utf8').trim() +
  ',org.webosbrew.hbchannel|Homebrew Channel,io.github.mbenitez343.homecraft|Homecraft');
const cfg = require(process.argv[3]);
cfg.updates.automatic = true;
delete cfg.updates.ignoredVersion;
fs.writeFileSync(process.argv[3], JSON.stringify(cfg));
JS
    : > "$UPDATE_LOG"
    : > "$LUNA_LOG"
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_KEEP_CONFIG=1 HOMEPLUS_PREVIEW_UPDATES=ready HOMEPLUS_PREVIEW_UPDATE_LOG="$UPDATE_LOG" HOMEPLUS_PREVIEW_LUNA_LOG="$LUNA_LOG"
    shot updates-homecraft "" 3200
    shot updates-homecraft-open ".......O" 4300
    node - "$UPDATE_LOG" "$LUNA_LOG" <<'JS'
const fs = require('fs'), assert = require('assert');
const calls = fs.readFileSync(process.argv[3], 'utf8').trim().split('\n').map(JSON.parse);
const opened = calls.filter(l => l.uri === 'luna://com.webos.applicationManager/launch').map(l => l.params.id);
assert.deepStrictEqual(opened, ['io.github.mbenitez343.homecraft'], 'OK must prefer Homecraft');
assert.strictEqual(fs.readFileSync(process.argv[2], 'utf8'), '', 'opening the store must not keep or install a release');
JS
    exit 0 ;;
  language) # another language while Home+ runs: the stand-in TV's turns to the test language (marked checked here, so
            # Automatic follows it), on the home screen and with Settings open on General. Home+ isn't started again.
    LOCALES=${TMPDIR:-/tmp}/homeplus-preview-locales
    node "$ROOT/tools/locales.mjs" pseudo "$LOCALES" >/dev/null
    node -e 'const fs = require("fs"), l = JSON.parse(fs.readFileSync(process.argv[1])); l.status = "checked";
             fs.writeFileSync(process.argv[1], JSON.stringify(l))' "$LOCALES/qps.json"
    export HOMEPLUS_LOCALES_DIR="$LOCALES"
    tv() { # its menu language: English, then the test language $1 ms after the service asked
      echo "{\"getSystemSettings\":[[0,{\"settings\":{\"localeInfo\":{\"locales\":{\"UI\":\"en-US\"}}}}],[$1,{\"settings\":{\"localeInfo\":{\"locales\":{\"UI\":\"qps\"}}}}]]}"
    }
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_SUBSCRIPTIONS="$(tv 3000)"
    shot language-home "" 4500
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_SUBSCRIPTIONS="$(tv 6000)"
    shot language-settings "UODDDDRODDD" 7500
    # Settings -> General -> Language, the test language a draft again, so Automatic doesn't follow the TV to it:
    # the one-time offer, the row, its list, the draft picked, and its Report a Wrong Line QR sheet
    node "$ROOT/tools/locales.mjs" pseudo "$LOCALES" >/dev/null
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TV_LANGUAGE=qps
    shot language-offer "" 3500
    service HOMEPLUS_PREVIEW=1
    shot language-row "UODDDDRODDDR" 5600
    shot language-list "UODDDDRODDDRO" 6000
    shot language-picked "UODDDDRODDDRODO" 7000 # (the test language is listed before English: "[" sorts first)
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_LANGUAGE=qps
    shot language-draft-list "UODDDDRODDDRO" 6000
    shot language-report "UODDDDRODDDRODDDDDUO" 7400
    exit 0 ;;
  remote) shot remote "UODDDDROO" 4800; exit 0 ;;
  remote-default) shot remote-default "UODDDDROODDDDDOO" 6700; exit 0 ;;
  remote-startup) shot remote-startup "UODDDDROODO" 5600; exit 0 ;;
  remote-chooser) chooser HOMEPLUS_PREVIEW=1; shot remote-chooser "UODDDDROR" 4800; exit 0 ;;
  remote-hook) # LG Input Hook doesn't start (as in the full run, below)
    no_hook
    shot remote-hook "UODDDDROODDO" 4800
    grep -q homeplus-settings "$HOOK/keybinds.json"
    shot remote-hook-restored "UODDDDROODDDDDODOUO" 7200
    if grep homeplus- "$HOOK/keybinds.json"; then echo "remote-hook-restored: Home+'s binds are still there" >&2; exit 1; fi
    exit 0 ;;
  webos-4) # what a TV on webOS 4.0 can't do (as in the full run, below)
    webos_4
    shot webos-4-remote "UODDDDRO" 4600
    shot webos-4-advanced "UODDDDROODDO" 4800
    shot webos-4-control-center "UO" 3600
    exit 0 ;;
  about) # Settings -> About: into it, down to the last row on show and to its last row, and its sheets (as in the full run, below)
    shot settings-about "UODDDDRODDDDDDD" 5200
    shot about-edge "UODDDDRODDDDDDDODDD" 6000
    shot about-rows "UODDDDRODDDDDDDODDDDD" 6000
    shot about-github "UODDDDRODDDDDDDODDO" 6400
    shot about-report "UODDDDRODDDDDDDODDDO" 6600
    shot about-acknowledgements "UODDDDRODDDDDDDODDDDO" 6500
    shot settings-remove "UODDDDRODDDDDDDODDDDDO" 6700
    exit 0 ;;
  large-text) # Large Text in the Control Center, its lists, Recents and a toast; On-screen tips off in Recents (as in
              # the full run, below)
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":1}'
    shot large-control-center "UO" 3600
    shot large-recents "B" 3800
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2}'
    shot xl-control-center "UO" 3600
    shot xl-cc-picture "UODDLDO" 4400
    shot xl-cc-editing "UOHO" 4800
    shot xl-cc-gallery "UOHOLDDDDO" 5800
    shot xl-recents "B" 3800
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2}'
    shot xl-toast "......UO" 3400
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"hideHints":true}'
    shot recents-no-tips "B" 3800
    exit 0 ;;
  wallpaper) # a picture of your own behind apps with no artwork: its row, the phone's page, one sent, the home
             # screen with it, its sheet, removing it, Apps Without Artwork, the wallpaper behind the apps below the
             # first row, and an Immich album's (as in the full run, below)
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_KEYS_HOST=192.168.1.23
    shot wallpaper-row "UODDDDRODODDDDDD" 5800
    shot wallpaper-phone "UODDDDRODODDDDDDO" 6400
    asks display
    shot wallpaper-from-app "" 4800
    wait $ASKS || { echo "wallpaper-from-app: the service didn't ask Home+ for the page" >&2; exit 1; }
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_KEYS_HOST=192.168.1.23
    phone "$ASSETS/wallpaper.jpg"
    shot wallpaper-saved "UODDDDRODODDDDDDO" 6400
    wait $PHONE || { echo "wallpaper-saved: the picture didn't reach the page" >&2; exit 1; }
    cmp "$ASSETS/wallpaper.jpg" "$HOMEPLUS_CONFIG_DIR/wallpaper.jpg"
    shot wallpaper "" 3000
    shot wallpaper-sheet "UODDDDRODODDDDDDO" 6400
    shot wallpaper-removed "UODDDDRODODDDDDDODO" 7000
    if [ -e "$HOMEPLUS_CONFIG_DIR/wallpaper.jpg" ]; then echo "wallpaper-removed: the picture is still there" >&2; exit 1; fi
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_WALLPAPER=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false}'
    shot wallpaper-artless "......R" 5200
    shot wallpaper-apps-row "UUODDDDRODODDDDDDD" 6000
    shot wallpaper-apps-trending "UUODDDDRODODDDDDDDR" 6400
    node -e 'const p = require(process.argv[1]).prefs; if (p.appsWithoutArtwork !== "trending") process.exit(1)' "$HOMEPLUS_CONFIG_DIR/config.json"
    shot wallpaper-trending "......R" 5200
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_WALLPAPER=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false}'
    shot wallpaper-grid "......D" 5200
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_WALLPAPER=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false,"iconLook":"clear"}'
    shot wallpaper-grid-clear "......DR" 5200
    album_wallpaper
    exit 0 ;;
  settings-key) # the remote's Settings key with the focus below the first row: the Control Center over the rows,
                # and closed, the tile it was pressed on in focus again, as before the key; the Input key and its
                # list of inputs the same (as in the full run, below)
    shot scrolled "DR" 3000
    shot settings-key-row "DRS" 3600
    shot settings-key-back "DRS....B" 4200
    shot input-key-row "DRI" 3600
    shot input-key-back "DRI....B" 4200
    exit 0 ;;
  pointer-entry)
    pointer_case pointer-home netflix "......ML.X.YVJC" "500,850 800,850"
    pointer_case pointer-home-move youtube.leanback.v4 "......ML.X.YVJMC" "500,850 800,850 500,850"
    pointer_case pointer-cold netflix "......VJC" "800,850"
    exit 0 ;;
  "") ;;
  *) echo "Unknown HOMEPLUS_PREVIEW_SCENE: $HOMEPLUS_PREVIEW_SCENE" >&2; exit 1 ;;
esac
shot home "" 2500
inputs_row
service HOMEPLUS_PREVIEW=1
shot stremio "RR" 3000
shot stremio-shelf "RRUR" 3500
shot scrolled "DR" 3000
# The remote's Settings key there (S: as the service's event asks for it). The Control Center opens from the clock,
# which the home screen has scrolled away below the first row: it's over the rows, the tile the key was pressed on
# marked, and closed with Back that tile is in focus again, the screen as it was before the key (scrolled).
shot settings-key-row "DRS" 3600
shot settings-key-back "DRS....B" 4200
# ...and its Input key (I), which opens the Control Center on its inputs alone: the same
shot input-key-row "DRI" 3600
shot input-key-back "DRI....B" 4200
shot sheet "H" 3500
shot topbar "U" 3000
shot control-center "UO" 3600
shot cc-picture "UODDLDO" 4400
shot cc-editing "UOHO" 4800
shot cc-options "UOHOH" 5400
shot cc-gallery "UOHOLDDDDO" 5800
shot settings "UODDDDRO" 4400
shot recents "B" 3800
shot settings-display "UODDDDRODO" 4600
shot settings-shelf-details "UODDDDRODODDDDD" 5600
# Settings: Right on a row changes it in place (Dim After, one step on), and About, at the end of its pages
shot settings-step "UODDDDRODOR" 4800
shot settings-about "UODDDDRODDDDDDD" 5200
# into About: down to the last row on show, with more below (the row in focus is drawn in full, at the list's edge
# too), and to its last row (the list scrolls); its QR codes for a phone, Home+'s page on GitHub and the form for a
# compatibility report; its notices; and Remove Home+'s question
shot about-edge "UODDDDRODDDDDDDODDD" 6000
shot about-rows "UODDDDRODDDDDDDODDDDD" 6000
shot about-github "UODDDDRODDDDDDDODDO" 6400
shot about-report "UODDDDRODDDDDDDODDDO" 6600
shot about-acknowledgements "UODDDDRODDDDDDDODDDDO" 6500
shot settings-remove "UODDDDRODDDDDDDODDDDDO" 6700
shot last-row "DD" 3500
shot move-hint "H.O" 3800
shot pointer-settings "MCM" 4200 "1790,80 960,600"
shot crossfade "R" 1590
shot pointer-then-keys "MUC" 4200 "1660,850"
# hold OK on an app, Sort by Name: it asks first, on Cancel; and the apps sorted (the focus stays on its app). Last
# with this service: the next one starts with no saved order
shot sort-ask "H.DDO" 4200
shot sort-done "H.DDO.UO" 4800
service HOMEPLUS_PREVIEW_PREFS='{"reduceTransparency":true}'
shot reduce-transparency "UODDDDRO" 4400
# app tiles: dark tiles; glass over the grid's background; Settings -> App Tiles, Tinted's
# colours focused and one step on
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"iconLook":"dark"}'
shot icons-dark "" 2500
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"iconLook":"clear"}'
shot icons-clear "DR" 3000
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"iconLook":"tinted","iconTint":"Teal"}'
shot icons-tinted "UODDDDRODDODR" 6400
# media servers: Jellyfin's and Plex's Continue Watching, and a sign-in with a QR code
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_AMBIENT=1 HOMEPLUS_PREVIEW_CC='[{"id":"power","size":"small"},{"id":"ambientLight","size":"wide"},{"id":"screenCapture","size":"wide"},{"id":"soundMode","size":"wide"},{"id":"brightness","size":"wide"},{"id":"pictureMode","size":"wide"},{"id":"toneMapping","size":"wide"},{"id":"sleepTimer","size":"small"},{"id":"recents","size":"small"},{"id":"settings","size":"small"}]'
shot cc-custom "UO" 3600
# with LG Input Hook (the Control Center over other apps) and PicCap: Settings -> Control Center
mkdir -p "$ASSETS/lginputhook"
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_AMBIENT=1 HOMEPLUS_INPUTHOOK_BINDS="$ASSETS/lginputhook/keybinds.json"
shot settings-cc "UODDDDRODDDO" 4600
# Add a Control with its first group's row full (the C3's layout): the next group goes under it
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_CC='[{"id":"power","size":"large"},{"id":"network","size":"wide"},{"id":"screenOff","size":"wide"},{"id":"sound","size":"wide"},{"id":"sleepTimer","size":"wide"},{"id":"pictureMode","size":"wide"},{"id":"eyeComfort","size":"wide"},{"id":"brightness","size":"wide"},{"id":"inputs","size":"small"},{"id":"accessibility","size":"small"},{"id":"settings","size":"small"}]'
shot cc-gallery-groups "UOHOLDDDDRO" 6000
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1
shot jellyfin "" 4500
shot plex "R" 4500
# Up into Jellyfin's Continue Watching (a moment first, for the carousel): what OK does on a title, hold OK on one
# you've started and on a next episode, which has nothing to start over, and OK
shot jellyfin-card "......U" 4500
shot jellyfin-card-sheet "......UH" 4800
shot jellyfin-next-sheet "......URRH" 5200
shot jellyfin-card-ok "......UO" 3400
# signing out asks first, and the question opens on Cancel: a stray OK keeps the sign-in (Up twice: Jellyfin's
# Continue Watching, then the clock)
shot signout-ask "UUODDDDRODDDDDOO" 6400
# Emby's Continue Watching; and signing in to it, from its app's menu: on a phone, from a QR code
watching
people
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_EMBY=1
shot emby "" 4500
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=signin HOMEPLUS_PREVIEW_EMBY=1 HOMEPLUS_KEYS_HOST=192.168.1.23
shot signin-emby "......H......DDDO" 6000
# Stremio's Continue Watching enriched by TMDB, through the real service and launcher together.
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_TMDB=1
shot stremio-details "RRUR" 5500
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_PREFS='{"topShelfDetails":"off"}'
shot stremio-details-off "RRUR" 5500
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_PREFS='{"topShelfDetails":"compact"}'
shot stremio-details-compact "RRUR" 5500
# Enable details on the same provider shelf that loaded plain cards while Off.
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_RECOMMENDATIONS=1 HOMEPLUS_PREVIEW_PREFS='{"topShelfDetails":"off","shelfTurns":false}'
shot provider-details-off "UU" 4500
shot provider-details-enabled "UUODDDDRODODDDDDRRBB" 10000
# Hold OK on an app with recommendations of its own: Hide Recommendations; OK on it, and its Top Shelf has what's
# popular on it (TMDB's), as for an app that publishes none; then its menu has Show Recommendations
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_RECOMMENDATIONS=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false}'
shot recommendations-sheet "......H" 4000
shot recommendations-hidden "......H.DDDO" 7000
shot recommendations-show-sheet "......H" 4000
# YouTube signed in (a stand-in Google), its own recommendations hidden, as on the C3: new videos from your
# subscriptions in its Top Shelf (the keys wait for the app list), the second one, and its menu, with no Show
# Recommendations while they show; then not signed in yet: Settings -> Accounts, and the code its sign-in shows
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_YOUTUBE=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false,"hiddenRecommendations":["youtube.leanback.v4"]}'
shot youtube-subscriptions "......R" 5000
shot youtube-browse "......R......UR" 5600
shot youtube-sheet "......R....H" 4800
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_YOUTUBE=signin
shot youtube-accounts "UODDDDRODDDDDODDDD" 5200
shot youtube-signin "UODDDDRODDDDDODDDDO" 6400
# Trakt's sign-in (a stand-in Trakt, whose code runs out after 2 s): Settings -> Accounts, the code it shows, and once
# that has run out, when Home+ next asks about it: the code has gone, and a toast says so
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TRAKT=1
shot trakt-signin "UODDDDRODDDDDODO" 5800
shot trakt-expired "UODDDDRODDDDDODO" 9000
# Stremio Origin as Stremio's app, as on the C3 (a stand-in for its receiver). Not paired: OK plays its titles (by
# the app's own link: the line under one says so); hold OK's Play From Beginning offers to pair; pairing opens it,
# and back in Home+ (the Home button) its code is typed on a row of keys (two digits so far), then a wrong code;
# Settings -> Accounts. Paired: hold OK has Play From Beginning, and unpairing asks first. (A hold takes 800 ms of
# the keys: the six waits after it keep the next keys 150 ms apart.)
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_STREMIO_ORIGIN=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false}'
shot origin-browse "......RR......U" 4200
shot origin-offer "......RR......UH......O" 5800
shot origin-code "......RR......UH......OO.X...Y......ORO" 8450
shot origin-wrong "......RR......UH......OO.X...Y......OOOO......" 9450
shot origin-accounts "UODDDDRODDDDDOD" 5000
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_STREMIO_ORIGIN=paired HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false}'
shot origin-card-sheet "......RR......UH" 5000
shot origin-unpair "UODDDDRODDDDDODO" 5600
# streaming apps: what's popular on them (a mock TMDB), turning, and stepping through with Up
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1
shot popular "" 5200
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_PREFS='{"topShelfDetails":"compact"}'
shot popular-compact "" 5200
shot popular-browse "URR" 5600
# A picture of your own behind apps that have no artwork: Settings -> Display & OLED -> Wallpaper. None yet: the
# row, and OK on it, a QR code for a phone; OK on that row in the Settings over another app opens Home+ on it,
# as the QR code needs Home+'s own screen. A phone sends one (as the page's script does): the page closes, the
# row says On, and the home screen has it behind Netflix, with no big tile over it; OK on the row then asks what
# to do with it, and Remove Wallpaper takes it away. With TMDB's key too, an app with nothing of its own (YouTube
# here) has the wallpaper, not what's trending, and Apps Without Artwork changes that. (Behind the apps below the
# first row: further down.)
service HOMEPLUS_PREVIEW=1 HOMEPLUS_KEYS_HOST=192.168.1.23
shot wallpaper-row "UODDDDRODODDDDDD" 5800
shot wallpaper-phone "UODDDDRODODDDDDDO" 6400
asks display
shot wallpaper-from-app "" 4800
wait $ASKS || { echo "wallpaper-from-app: the service didn't ask Home+ for the page" >&2; exit 1; }
service HOMEPLUS_PREVIEW=1 HOMEPLUS_KEYS_HOST=192.168.1.23
phone "$ASSETS/wallpaper.jpg"
shot wallpaper-saved "UODDDDRODODDDDDDO" 6400
wait $PHONE || { echo "wallpaper-saved: the picture didn't reach the page" >&2; exit 1; }
cmp "$ASSETS/wallpaper.jpg" "$HOMEPLUS_CONFIG_DIR/wallpaper.jpg"
shot wallpaper "" 3000
shot wallpaper-sheet "UODDDDRODODDDDDDO" 6400
shot wallpaper-removed "UODDDDRODODDDDDDODO" 7000
if [ -e "$HOMEPLUS_CONFIG_DIR/wallpaper.jpg" ]; then echo "wallpaper-removed: the picture is still there" >&2; exit 1; fi
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_WALLPAPER=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false}'
shot wallpaper-artless "......R" 5200
shot wallpaper-apps-row "UUODDDDRODODDDDDDD" 6000
shot wallpaper-apps-trending "UUODDDDRODODDDDDDDR" 6400
node -e 'const p = require(process.argv[1]).prefs; if (p.appsWithoutArtwork !== "trending") process.exit(1)' "$HOMEPLUS_CONFIG_DIR/config.json"
shot wallpaper-trending "......R" 5200
# Below the first row the wallpaper is behind the apps, sharp and dimmed, where the Top Shelf's picture was,
# blurred: under Netflix, whose Top Shelf has a title's picture of its own (the wallpaper shows nowhere on such a
# first row), and with the tiles in Clear, frosted glass over the wallpaper, not over that title's picture.
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_WALLPAPER=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false}'
shot wallpaper-grid "......D" 5200
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_WALLPAPER=1 HOMEPLUS_PREVIEW_PREFS='{"shelfTurns":false,"iconLook":"clear"}'
shot wallpaper-grid-clear "......DR" 5200
album_wallpaper
# (the service the scenes below had before the wallpaper's came in between)
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_TMDB=1 HOMEPLUS_PREVIEW_PREFS='{"topShelfDetails":"compact"}'
# back from an app opened from Stremio's tile (the Home button, a moment later): as it was left, Stremio's tile
# focused and its Continue Watching in the Top Shelf, in on the first frame back (kept while hidden), which comes
# into focus from blurred and dim (the shot is that first frame: this machine's frames can take longer than the
# 700 ms; Y is at 4950). The keys wait a moment for the app list: on a busy machine a Right came before it, and
# the scene opened another app.
shot back-focus "......RR......O.X......Y" 4960
shot back-home "......RR......O.X......Y" 5800
# ...and away long enough that it let go of its render targets (HOMEPLUS_TARGETS_KEPT_MS: 30 s on the TV): the
# first frame back makes them again, and the home screen is as it is after a moment away (check-screens.py)
export HOMEPLUS_TARGETS_KEPT_MS=300
shot back-later "......RR......O.X......Y" 5800
unset HOMEPLUS_TARGETS_KEPT_MS
# at rest, the loop sleeps (the TV's CPU and GPU are PicCap's and HyperHDR's too), also with Stremio's
# Continue Watching turning its pages, and with the home screen scrolled more than 512 px (from there on a float's steps
# are coarse: once, it never came to rest there; four columns, for the rows that takes)
service HOMEPLUS_PREVIEW=1
rest stremio "RR"
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"columns":4}'
rest scrolled "D"
# no app list (webOS lists none): after its tries the launcher says it couldn't start, and rests
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_NO_APPS=1
shot no-apps "" 28000
rest no-apps ""
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=signin
shot signin-plex "UODDDDRODDDDDODDDO" 6400
service HOMEPLUS_PREVIEW=1
# Access from Settings, and directly from the welcome screen. The Home check
# is temporary, so isolate it from the subsequent fresh install.
shot remote "UODDDDROO" 5000
shot remote-guide "UODDDDROODDDDOD" 6500
shot accessibility "UODDDDRODDDDO" 5600
shot accessibility-presets "UODDDDRODDDDOOD" 6400
shot accessibility-large "UODDDDRODDDDOODO....D" 7800
node -e 'const p = require(process.argv[1]).prefs; if (p.accessibilityPreset !== "read" || p.columns !== 4 || !p.highContrast) process.exit(1)' "$HOMEPLUS_CONFIG_DIR/config.json"
shot accessibility-home "" 3500
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"showNames":true}'
shot accessibility-names "" 3500
# Large Text reaches Home+'s own Control Center, its lists, Recents and a toast, as it does the ones over other apps
# (Large, then Extra Large: a control's name and value, a list's rows, the editing hints, the names over Recents'
# cards, "Opening Jellyfin..."); and with On-screen tips off, Recents says nothing under its cards
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":1}'
shot large-control-center "UO" 3600
shot large-recents "B" 3800
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2}'
shot xl-control-center "UO" 3600
shot xl-cc-picture "UODDLDO" 4400
shot xl-cc-editing "UOHO" 4800
shot xl-cc-gallery "UOHOLDDDDO" 5800
shot xl-recents "B" 3800
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2}'
shot xl-toast "......UO" 3400
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_PREFS='{"hideHints":true}'
shot recents-no-tips "B" 3800
service HOMEPLUS_PREVIEW_FRESH=1
shot first-run-welcome "" 3000
shot first-run-access "DDO" 3800
shot first-run-home "O" 3300
shot first-run-check "O.O" 4600
service HOMEPLUS_PREVIEW_FRESH=1
shot first-run-tiles "O.DO......RR" 5200
shot first-run-done "O.DO......RRDO" 6200
node -e 'const c = require(process.argv[1]); if (!c.onboarded || c.prefs.iconLook !== "clear") process.exit(1)' "$HOMEPLUS_CONFIG_DIR/config.json"
# LG Input Hook doesn't start, with Home+'s binds in it: Remote & Startup says that the Settings and Input keys are LG's,
# OK on one says why it stays so (and leaves the binds), and Restore LG Defaults takes them away all the same
no_hook
shot remote-hook "UODDDDROODDO" 4800
grep -q homeplus-settings "$HOOK/keybinds.json"
shot remote-hook-restored "UODDDDROODDDDDODOUO" 7200
if grep homeplus- "$HOOK/keybinds.json"; then echo "remote-hook-restored: Home+'s binds are still there" >&2; exit 1; fi
# A TV on webOS 4.0: the Settings and Input keys are LG's, and OK on one says why, with no word of LG Input Hook; no
# Default Home App, and no choice of No Flash; no Sleep Timer in the Control Center
webos_4
shot webos-4-remote "UODDDDRO" 4600
shot webos-4-advanced "UODDDDROODDO" 4800
shot webos-4-control-center "UO" 3600
# Home Chooser installed beside Home+: it sets what the Home button opens, so the Remote page and the welcome's
# Home question ask it for Home+ (and with no LG Input Hook here, the page says what would take the Settings and Input keys)
chooser HOMEPLUS_PREVIEW=1
shot remote-chooser "UODDDDROR" 4800
chooser HOMEPLUS_PREVIEW_FRESH=1
shot first-run-home-chooser "O" 3300
shot first-run-chooser-skip "O.DO" 4300
chooser HOMEPLUS_PREVIEW_FRESH=1 HOMEPLUS_PREVIEW_PREFS='{"largeText":2,"strongFocus":true,"highContrast":true}'
shot first-run-xl-welcome "" 3000
shot first-run-xl-home "O" 3300
shot first-run-xl-tiles "O.DO......RR" 5200
service HOMEPLUS_PREVIEW_UNROOTED=1
shot first-run-no-hbc "" 6000
# the old Home+ (com.github.pmiraka.homeplus, Home+'s id up to 0.14.0) still installed: its service answers
service HOMEPLUS_PREVIEW_OLD=1
shot old-home-plus "" 3000
# Settings -> General -> Language: Automatic, its list, the one-time draft offer (as a notice and in the welcome
# steps), and a picked draft's note and Report a Wrong Line QR code. In the English run, an empty draft keeps every
# text in English so text-places.tsv records their room.
service HOMEPLUS_PREVIEW=1
shot settings-general "UODDDDRODDDR" 5600
shot settings-language "UODDDDRODDDRO" 6000
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_LANGUAGE= HOMEPLUS_PREVIEW_TV_LANGUAGE=de-DE
shot language-offer "" 3500
service HOMEPLUS_PREVIEW_FRESH=1 HOMEPLUS_PREVIEW_LANGUAGE= HOMEPLUS_PREVIEW_TV_LANGUAGE=de-DE
shot first-run-language "O" 3500
if [ -z "${HOMEPLUS_PREVIEW_LANGUAGE:-}" ]; then
  DRAFT_DIR=${TMPDIR:-/tmp}/homeplus-preview-draft
  mkdir -p "$DRAFT_DIR"
  echo '{"name":"Draft","status":"draft","strings":{}}' > "$DRAFT_DIR/xx.json"
  OLD_LOCALES_DIR=$HOMEPLUS_LOCALES_DIR
  export HOMEPLUS_LOCALES_DIR="$DRAFT_DIR"
  service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_LANGUAGE=xx
else
  service HOMEPLUS_PREVIEW=1
fi
shot language-draft "UODDDDRODDDR" 5600
shot language-draft-list "UODDDDRODDDRO" 6000
shot language-report "UODDDDRODDDRODDDDDDDDDDDDDDDDDDDDUO" 8200
[ -z "${OLD_LOCALES_DIR:-}" ] || export HOMEPLUS_LOCALES_DIR="$OLD_LOCALES_DIR"
# where each of Home+'s texts was drawn, for measuring a translation there (native/test/text-places.tsv): of
# the English only, and it fails if one of them had to be cut
[ -n "${HOMEPLUS_PREVIEW_LANGUAGE:-}" ] || node "$ROOT/tools/locales.mjs" places "$HOMEPLUS_TEXT_PLACES"

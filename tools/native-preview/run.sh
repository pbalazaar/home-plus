#!/bin/sh
# Renders native Home+ screenshots into preview/native-*.png using the harness.
# HOMEPLUS_PREVIEW_SCENE=updates|updates-installer|updates-preserved|remote|remote-default|remote-startup|remote-chooser|pointer-entry runs just that workflow.
# HOMEPLUS_PREVIEW_DEFAULT_HOME=supported|unsupported|failure models default-home support.
# HOMEPLUS_PREVIEW_OUT: another folder for them (tools/test.sh uses a fresh one).
set -e
HERE=$(cd "$(dirname "$0")" && pwd)
ROOT=$(cd "$HERE/../.." && pwd)
OUT=${HOMEPLUS_PREVIEW_OUT:-$ROOT/preview}
OUT=$(mkdir -p "$OUT" && cd "$OUT" && pwd)
ASSETS=${TMPDIR:-/tmp}/homeplus-native-preview
# the service writes its API token here and the launcher reads it (on the TV: the app folder)
export HOMEPLUS_TOKEN_FILE=${TMPDIR:-/tmp}/homeplus-api-token
# ...and its config goes here, so no root is needed
export HOMEPLUS_CONFIG_DIR=${TMPDIR:-/tmp}/homeplus-preview-config
python3 "$HERE/make-assets.py" "$ASSETS" "$ROOT/native/assets/fonts/Inter-Bold.ttf" > "$ASSETS.apps" && mv "$ASSETS.apps" "$ASSETS/apps.txt"
make -s -C "$ROOT/native"
service() { # start the harness service with the given environment
  [ -n "${SVC:-}" ] && kill $SVC 2>/dev/null && sleep 0.5
  env "$@" NODE_PATH="$HERE/stub" node "$HERE/harness.js" "$ASSETS" "$ROOT/service" & SVC=$!
  sleep 1
}
chooser() { # the harness service, with Home Chooser installed beside Home+ on a webOS 9 TV
  APPS=${TMPDIR:-/tmp}/homeplus-preview-apps
  mkdir -p "$APPS/org.webosbrew.homechooser" "$APPS/com.github.pbalazaar.homeplus"
  echo '{"id":"org.webosbrew.homechooser","title":"Home Chooser"}' > "$APPS/org.webosbrew.homechooser/appinfo.json"
  echo 'Rockhopper release 9.2.1-1 (preview)' > "$APPS/starfish-release"
  service "$@" HOMEPLUS_APP_DIR="$APPS/com.github.pbalazaar.homeplus" HOMEPLUS_STARFISH_RELEASE="$APPS/starfish-release"
}
trap 'kill $SVC 2>/dev/null; rm -rf "$HOMEPLUS_CONFIG_DIR" "${TMPDIR:-/tmp}/homeplus-preview-apps"' EXIT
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
case "${HOMEPLUS_PREVIEW_SCENE:-}" in
  updates)
    UPDATE_LOG="$OUT/update-actions.jsonl"
    : > "$UPDATE_LOG"
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_UPDATES=ready HOMEPLUS_PREVIEW_UPDATE_LOG="$UPDATE_LOG"
    shot updates-about "UODDDDRODDDDDDDO" 5600
    shot updates-ready "UODDDDRODDDDDDDOO" 6500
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
    exit 0 ;;
  updates-installer)
    UPDATE_LOG="$OUT/update-actions.jsonl"
    UPDATE_RECEIPT="$OUT/update-receipt.json"
    UPDATE_MODE=${HOMEPLUS_PREVIEW_UPDATE_MODE:-ready}
    UPDATE_TARGET=${HOMEPLUS_PREVIEW_UPDATE_TARGET:-upstream}
    EXPECTED_BACKUP_FILES=6
    [ "$UPDATE_MODE" != preserved ] || EXPECTED_BACKUP_FILES=7
    : > "$UPDATE_LOG"; rm -f "$UPDATE_RECEIPT" "$UPDATE_RECEIPT.log"
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_UPDATES="$UPDATE_MODE" HOMEPLUS_PREVIEW_UPDATE_LOG="$UPDATE_LOG" \
      HOMEPLUS_PREVIEW_UPDATE_REAL_WORKER=1 HOMEPLUS_PREVIEW_UPDATE_RECEIPT="$UPDATE_RECEIPT"
    shot updates-installer-about "UODDDDRODDDDDDDO" 5600
    shot updates-installer-ready "UODDDDRODDDDDDDOO" 6500
    shot updates-installer-confirmed "UODDDDRODDDDDDDOO.......DO" 8200
    count=0
    while [ ! -s "$UPDATE_RECEIPT" ] && [ "$count" -lt 300 ]; do sleep 0.1; count=$((count + 1)); done
    if [ ! -s "$UPDATE_RECEIPT" ]; then cat "$UPDATE_RECEIPT.log" >&2; echo "real update worker produced no receipt" >&2; exit 1; fi
    node - "$UPDATE_LOG" "$UPDATE_RECEIPT" "$UPDATE_TARGET" "$EXPECTED_BACKUP_FILES" <<'JS'
const fs = require('fs'), assert = require('assert');
const rows = fs.readFileSync(process.argv[2], 'utf8').trim().split('\n').map(JSON.parse);
const install = rows.find(row => row.action === 'install');
assert(install && install.version === '99.0.0' && install.target === process.argv[4] && /^[0-9a-f]{64}$/.test(install.confirmation),
  'native must submit the exact displayed release confirmation and target');
const receipt = JSON.parse(fs.readFileSync(process.argv[3]));
assert.strictEqual(receipt.phase, 'completed'); assert.strictEqual(receipt.active, false);
assert.strictEqual(receipt.backupHash, receipt.expectedBackupHash); assert.strictEqual(receipt.backupFiles, Number(process.argv[5]));
assert.strictEqual(receipt.installedVersion, '99.0.0'); assert.deepStrictEqual(receipt.health, ['99.0.0', '99.0.0']);
assert.deepStrictEqual(receipt.events, ['install-target', 'elevate', 'health-99.0.0', 'health-99.0.0', 'normal-entry', 'live-home-restore']);
assert.strictEqual(receipt.homeRestored, true);
JS
    exit 0 ;;
  updates-preserved)
    UPDATE_LOG="$OUT/update-actions.jsonl"
    : > "$UPDATE_LOG"
    service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_UPDATES=preserved HOMEPLUS_PREVIEW_UPDATE_LOG="$UPDATE_LOG"
    shot updates-preserved "UODDDDRODDDDDDDOO" 6500
    node - "$UPDATE_LOG" <<'JS'
const fs = require('fs'), assert = require('assert');
const rows = fs.readFileSync(process.argv[2], 'utf8').trim().split('\n').map(JSON.parse);
assert(rows.some(row => row.action === 'check'), 'preserved preview must request a real check');
assert(!rows.some(row => row.action === 'install'), 'the unconfirmed preserved preview must not install');
JS
    exit 0 ;;
  remote) shot remote "UODDDDROO" 4800; exit 0 ;;
  remote-default) shot remote-default "UODDDDROODO" 5600; exit 0 ;;
  remote-startup) shot remote-startup "UODDDDROODDO" 5600; exit 0 ;;
  remote-chooser) chooser HOMEPLUS_PREVIEW=1; shot remote-chooser "UODDDDROR" 4800; exit 0 ;;
  pointer-entry)
    pointer_case pointer-home netflix "......ML.X.YVJC" "500,850 800,850"
    pointer_case pointer-home-move youtube.leanback.v4 "......ML.X.YVJMC" "500,850 800,850 500,850"
    pointer_case pointer-cold netflix "......VJC" "800,850"
    exit 0 ;;
  "") ;;
  *) echo "Unknown HOMEPLUS_PREVIEW_SCENE: $HOMEPLUS_PREVIEW_SCENE" >&2; exit 1 ;;
esac
shot home "" 2500
shot stremio "RR" 3000
shot stremio-shelf "RRUR" 3500
shot scrolled "DR" 3000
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
shot settings-remove "UODDDDRODDDDDDDODDO" 6200
shot last-row "DD" 3500
shot move-hint "H.O" 3800
shot pointer-settings "MCM" 4200 "1790,80 960,600"
shot crossfade "R" 1590
shot pointer-then-keys "MUC" 4200 "1660,850"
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
shot recommendations-hidden "......H.DDO" 7000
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
# Continue Watching turning its pages
service HOMEPLUS_PREVIEW=1
rest stremio "RR"
# no app list (webOS lists none): after its tries the launcher says it couldn't start, and rests
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_NO_APPS=1
shot no-apps "" 28000
rest no-apps ""
service HOMEPLUS_PREVIEW=1 HOMEPLUS_PREVIEW_MEDIA=signin
shot signin-plex "UODDDDRODDDDDODDDO" 6400
service HOMEPLUS_PREVIEW=1
# first run: a fresh install welcomes you, then asks about the Home button, Continue Watching (Stremio's
# signed in; Jellyfin and Plex can be; Trakt's and TMDB's keys are pasted on a phone, from a QR code) and the app
# tiles (Dark picked: the tiles behind change), and ends on a tip or two; with LG Input Hook, about the remote's
# buttons too. An unelevated service with no Homebrew Channel (no luna-send here) shows that screen
service HOMEPLUS_PREVIEW_FRESH=1 HOMEPLUS_KEYS_HOST=192.168.1.23
shot first-run-welcome "" 3000
shot first-run-home "O" 3300
shot first-run-accounts "OO" 3600
shot first-run-add-keys "OODDDDO" 4600
shot first-run-tiles "OODDDDDODO" 4600
shot first-run-done "OODDDDDODDDDO" 4900
service HOMEPLUS_PREVIEW_FRESH=1 HOMEPLUS_INPUTHOOK_BINDS="$ASSETS/lginputhook/keybinds.json"
shot first-run-keys "OO" 3600
# Home Chooser installed beside Home+: it sets what the Home button opens, so the Remote page and the welcome's
# Home question ask it for Home+ (and with no LG Input Hook here, the page says what would take the Settings and Input keys)
chooser HOMEPLUS_PREVIEW=1
shot remote-chooser "UODDDDROR" 4800
chooser HOMEPLUS_PREVIEW_FRESH=1
shot first-run-home-chooser "O" 3300
service HOMEPLUS_PREVIEW_UNROOTED=1
shot first-run-no-hbc "" 6000
# the old Home+ (com.github.pmiraka.homeplus, Home+'s id up to 0.14.0) still installed: its service answers
service HOMEPLUS_PREVIEW_OLD=1
shot old-home-plus "" 3000

/* Home+ helper service.
 *
 * Runs on the TV as a webOS JS service. Once elevated (see README) it can call
 * the application manager on the launcher's behalf, and it talks to the Stremio
 * API so the launcher never holds your Stremio auth key. The native launcher
 * (com.github.pbalazaar.homeplus) uses its local HTTP API; Luna methods are for
 * terminal setup (Trakt, Stremio, Home button) and the boot script.
 */
'use strict';

const fs = require('fs');
const path = require('path');
const os = require('os');
const https = require('https');
const http = require('http');
const dns = require('dns');
const pkg = require('./package.json');
const { requestJSON, onThisTV, requestOptions } = require('./net');
const Service = require('webos-service');
const callers = require('./callers');
const png = require('./png');
const tmp = require('./tmp');
const remove = require('./remove');
const { mkdirSync } = require('./mkdir');
const { sortStable } = require('./sort');
const { URL } = require('url');
const lang = require('./lang');
const { tr, tn, problem } = lang;

const service = new Service(pkg.name);

// A bad request or a failed fetch must never take the root service (and with it
// the Home button) down: log it and keep serving.
process.on('uncaughtException', (e) => log('uncaught:', (e && e.stack) || e));
process.on('unhandledRejection', (e) => log('unhandled rejection:', (e && e.stack) || e));

// Diagnostics: /tmp/homeplus-service.log (begun anew on each service start, the one before kept as
// homeplus-service.log.1; capped at 256 KB; only ever the service's own files: service/tmp.js). A restart
// of the TV empties /tmp: homeplus-boots.log keeps what each start-up did (service/boot-history.js).
// HOMEPLUS_LOG: tests keep theirs elsewhere.
const LOG = process.env.HOMEPLUS_LOG || '/tmp/homeplus-service.log';
try { tmp.write(LOG + '.1', tmp.read(LOG)); } catch (e) { /* none yet in this start-up */ }
try { tmp.write(LOG, ''); } catch (e) { /* ignore */ }
function log(...parts) {
  const line = new Date().toISOString() + ' ' + parts.map((p) => {
    if (typeof p === 'string') return p;
    try { return JSON.stringify(p); } catch (e) { return String(p); }
  }).join(' ') + '\n';
  try { tmp.append(LOG, line, 256 * 1024); } catch (e) { /* ignore */ }
}
log('start', { version: pkg.version, uid: process.getuid ? process.getuid() : null, node: process.version });
const APPMGR = 'luna://com.webos.applicationManager';
const STREMIO_API = 'https://api.strem.io/api/';
const CACHE_MS = 60 * 1000;
// Local image server. webOS won't let a developer-installed web app read other
// apps' files, so the (root) service hands icons to the page over localhost.
const IMAGE_PORT = Number(process.env.HOMEPLUS_PORT) || 47823; /* tests run their own copy on another port */
const MIME = { '.png': 'image/png', '.jpg': 'image/jpeg', '.jpeg': 'image/jpeg', '.webp': 'image/webp', '.gif': 'image/gif', '.svg': 'image/svg+xml' };

// ------------------------------------------------------------------ helpers

// A luna call's answer. One that never comes (a stuck service, a busy bus) mustn't keep a request
// waiting for good: after 15 s the call answers itself as the TV answers a refusal, which every
// caller handles (tests: HOMEPLUS_LUNA_TIMEOUT_MS).
const LUNA_TIMEOUT_MS = Number(process.env.HOMEPLUS_LUNA_TIMEOUT_MS) || 15000;
function luna(uri, params, timeout = LUNA_TIMEOUT_MS) {
  return new Promise((resolve) => {
    const timer = setTimeout(() => {
      log('luna: no answer from', uri);
      resolve({ returnValue: false, errorText: `no answer from ${uri}` });
    }, timeout);
    service.call(uri, params || {}, (m) => {
      clearTimeout(timer);
      resolve(m.payload);
    });
  });
}

function fail(msg, text) {
  msg.respond({ returnValue: false, errorText: String(text) });
}

// A luna method that only the TV's own tools and Home+ may call (service/callers.js)
function register(method, handler) {
  service.register(method, (msg) => {
    if (!callers.trusted(msg.sender)) {
      log('luna: refused', method, 'from', String(msg.sender || '?').slice(0, 80));
      return fail(msg, 'not permitted: Home+ answers only luna-send and Home+');
    }
    return handler(msg);
  });
}

// Config lives outside the app folder so reinstalling Home+ keeps you signed in.
// HOMEPLUS_CONFIG_DIR: tests and the desktop preview keep their config elsewhere (no root needed)
const CONFIG_DIRS = [process.env.HOMEPLUS_CONFIG_DIR, '/var/lib/homeplus', path.join(__dirname, 'data')].filter(Boolean);
let configPath = null;

function findConfigPath() {
  if (configPath) return configPath;
  for (const dir of CONFIG_DIRS) {
    try {
      mkdirSync(dir);
      fs.accessSync(dir, fs.constants.W_OK);
      configPath = path.join(dir, 'config.json');
      return configPath;
    } catch (e) { /* try the next one */ }
  }
  throw new Error('No writable config directory');
}

function readConfig() {
  try { return JSON.parse(fs.readFileSync(findConfigPath(), 'utf8')); } catch (e) { return {}; }
}

// Written whole or not at all: a power cut mid-write can't leave a truncated file behind (the new
// one is written beside it, flushed to the disk, then takes its place). mode: the new file's.
function writeFileAtomic(p, data, mode) {
  const beside = `${p}.${process.pid}.tmp`;
  try {
    const fd = fs.openSync(beside, 'w', mode);
    try {
      fs.writeFileSync(fd, data);
      fs.fsyncSync(fd);
    } finally {
      fs.closeSync(fd);
    }
    fs.renameSync(beside, p);
  } catch (e) {
    try { fs.unlinkSync(beside); } catch (e2) { /* never made */ }
    throw e;
  }
}

function writeConfig(cfg) {
  writeFileAtomic(findConfigPath(), JSON.stringify(cfg, null, 2), 0o600); /* sign-ins: root's only */
}

const POST_JSON_MAX = 4 * 1024 * 1024;
function postJSON(url, body) {
  return new Promise((resolve, reject) => {
    const data = JSON.stringify(body);
    const req = https.request(requestOptions(url, {
      method: 'POST',
      headers: { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(data) },
      timeout: 15000
    }), (res) => {
      let buf = '';
      res.setEncoding('utf8');
      res.on('data', (c) => {
        if (buf.length + c.length > POST_JSON_MAX) {
          req.destroy(new Error('Response too large from ' + url));
          return;
        }
        buf += c;
      });
      res.on('end', () => {
        if (res.complete === false) return; /* cut short: Node 12 ends it all the same ('close' rejects) */
        try { resolve(JSON.parse(buf)); } catch (e) { reject(new Error('Bad response from ' + url)); }
      });
      // The server hung up halfway through the reply: Node 16 and newer never end it, only close it
      res.on('close', () => { if (res.complete === false) reject(new Error('Connection closed before the reply was complete: ' + url)); });
    });
    req.on('timeout', () => req.destroy(new Error('Request timed out')));
    req.on('error', reject);
    req.end(data);
  });
}

async function stremio(method, body) {
  const r = await postJSON(STREMIO_API + method, body);
  if (r.error) throw new Error(r.error.message || JSON.stringify(r.error));
  return r.result;
}

// Stop webOS from reaping the service when it's idle: the image server has to stay up.
try {
  service.activityManager.create('keepAlive', () => {});
} catch (e) {
  log('keepAlive activity failed', String(e));
}

// ------------------------------------------------------------------ apps

// id -> { icon: [candidate paths], art: [candidate paths] }. Only paths the
// application manager reported are ever served.
let images = {};
let titles = {}; // app id -> title, for /api/featured

// Only an app's background image is artwork, and not LG's generic ones (square patterns in a
// colour): such apps get the glow made from their icon. Splash screens and Recents images are
// the app's logo, large.
const GENERIC_ART = /default_background|_preview\.(png|jpe?g)$/i;

function resolvePath(p, folder) {
  if (!p) return null;
  return p.startsWith('/') ? p : path.join(folder || '/', p);
}

let loggedSample = false;

function indexApps(apps) {
  const next = {};
  if (!loggedSample && apps && apps.length) {
    loggedSample = true;
    log('listApps', apps.length, 'apps; sample:', apps.slice(0, 3).map((a) => ({
      id: a.id, folderPath: a.folderPath, icon: a.icon, largeIcon: a.largeIcon, mediumIcon: a.mediumIcon, bgImage: a.bgImage
    })));
  }
  for (const a of apps || []) {
    const f = a.folderPath;
    next[a.id] = {
      icon: [a.extraLargeIcon, a.mediumLargeIcon, a.largeIcon, a.icon, a.mediumIcon].map((p) => resolvePath(p, f)).filter(Boolean),
      folder: f,
      art: [a.bgImage].map((p) => resolvePath(p, f)).filter((p) => p && !GENERIC_ART.test(path.basename(p)))
    };
  }
  images = next;
  titles = {};
  for (const a of apps || []) titles[a.id] = a.title || a.id;
}

async function listApps() {
  const r = await luna(APPMGR + '/listApps', {});
  if (r && r.apps) indexApps(r.apps);
  return r;
}

// An image file inside the app's own folder, symlinks resolved (a hostile app
// can't point its icon at /var/lib/homeplus/config.json); else null.
function insideApp(file, folder) {
  try {
    const real = fs.realpathSync(file), dir = fs.realpathSync(folder);
    return real.startsWith(dir + path.sep) && MIME[path.extname(real).toLowerCase()] && fs.statSync(real).isFile() ? real : null;
  } catch (e) {
    return null;
  }
}

function firstExisting(files, folder) {
  for (const f of files || []) {
    const ok = insideApp(f, folder);
    if (ok) return ok;
  }
  return null;
}

// When the reported files are missing, look for a likely icon in the app's folder.
function guessIcon(folder) {
  try {
    const names = fs.readdirSync(folder).filter((n) => /icon.*\.(png|jpe?g|webp)$/i.test(n));
    sortStable(names, (a, b) => (/large|big|130|256|512/i.test(b) ? 1 : 0) - (/large|big|130|256|512/i.test(a) ? 1 : 0));
    return names.length ? insideApp(path.join(folder, names[0]), folder) : null;
  } catch (e) {
    return null;
  }
}

async function imageFile(kind, id) {
  if (!images[id]) await listApps();
  const entry = images[id];
  if (!entry) { log('image: unknown app', id); return null; }
  if (!entry.folder) return null;
  let file = firstExisting(entry[kind], entry.folder);
  if (!file && kind === 'icon') file = guessIcon(entry.folder);
  if (!file && kind === 'icon') log('image: no icon file for', id, entry[kind], 'folder', entry.folder);
  return file;
}

// ------------------------------------------------------------------ Home button takeover
// Watches the foreground app; when LG's own home screen comes up (the Home
// button), launches Home+ instead. Settings live in config.json:
//   homeOverride: true/false (default true)
//   homeApps:     app ids that count as "LG home" (default below)
//   homeTarget:   app to open (default: Home+)

const DEFAULT_HOME_APPS = ['com.webos.app.home'];
const NATIVE_ID = 'com.github.pbalazaar.homeplus'; // the launcher; this service ships in its package
// Home+'s id up to 0.14.0. A new id is another app to webOS, installed beside the old one until that's
// uninstalled: a bind LG Input Hook's app made for it is still Home+'s, the old launcher stays out of
// the app list, and Remove Home+ takes what it left too.
const OLD_ID = 'com.github.pmiraka.homeplus';
let lastForeground = '';
let uninstalling = false; /* Remove Home+ has run: never take over Home or recreate setup files */
let resumeRun = null; // the title OK last asked to play: { app, seen }, seen once its app has been in front; null when dropped
let lastTakeover = 0;
let takeoverLanded = true; // did the launcher reach the front after our last takeover?

function homeTarget(cfg) {
  return cfg.homeTarget || NATIVE_ID;
}

// ---- no-flash mode (user-approved): replace LG home's start page while the service runs.
// The page LG's home app loads is bind-mounted (in memory only; nothing on disk
// changes) with a black page that immediately opens Home+. Rebooting without the
// service, or setHomeOverride {"mode":"watch"} / {"enabled":false}, restores LG's home.

const LG_HOME = 'com.webos.app.home';
const { execFile } = require('child_process');
let redirectTarget = null; // path we mounted over, if any

function redirectPage(target) {
  const ids = JSON.stringify([target]).replace(/</g, '\\u003c'); // no "</script>" from an id
  return `<!doctype html><html><head><meta charset="utf-8">
<style>html,body{margin:0;width:100%;height:100%;background:#000}</style></head><body><script>
// Home+ no-flash page: LG's home app now just opens Home+ (see the Home+ service).
var ids = ${ids}, bridges = [];
function open(i) {
  if (i >= ids.length) return;
  var b = new PalmServiceBridge();
  bridges.push(b);
  b.onservicecallback = function (m) {
    try { if (JSON.parse(m).returnValue === false) open(i + 1); } catch (e) { open(i + 1); }
  };
  b.call('luna://com.webos.applicationManager/launch', JSON.stringify({ id: ids[i] }));
}
open(0);
document.addEventListener('webOSRelaunch', function () { open(0); });
document.addEventListener('visibilitychange', function () { if (!document.hidden) open(0); });
</script></body></html>`;
}

function run(cmd, args) {
  return new Promise((resolve) => execFile(cmd, args, (err, stdout, stderr) => resolve({ err, out: String(stdout || stderr || '') })));
}

async function lgHomeEntry() {
  const r = await luna(APPMGR + '/listApps', {});
  const home = ((r && r.apps) || []).find((a) => a.id === LG_HOME);
  const folder = (home && home.folderPath) || `/usr/palm/applications/${LG_HOME}`;
  let info;
  try { info = JSON.parse(fs.readFileSync(path.join(folder, 'appinfo.json'), 'utf8')); } catch (e) { return { error: 'no appinfo in ' + folder }; }
  if (info.type && info.type !== 'web') return { error: `LG home is a ${info.type} app` };
  const main = path.join(folder, info.main || 'index.html');
  if (!fs.existsSync(main)) return { error: 'missing ' + main };
  return { main };
}

// LG's home app doesn't change while we run, so check once whether its page can be redirected.
let lgHomeChecked = null;
async function redirectAvailable() {
  if (!lgHomeChecked) lgHomeChecked = await lgHomeEntry();
  return !lgHomeChecked.error;
}

// No Flash: LG's home page redirected or, where it can't be (the C3's home is a native app), Home+'s
// key filter taking the Home key. Not offered while LG Input Hook's Home bind (Home+'s) takes it, nor
// while Home Chooser sets what Home opens.
async function noFlashAvailable() {
  if (homeChooser.installed()) return false;
  return ((await redirectAvailable()) || keyFilter.available()) && !hookHome();
}

async function mountRedirect() {
  if (redirectTarget) return true;
  const entry = await lgHomeEntry();
  if (entry.error) { log('no-flash mode unavailable:', entry.error); return false; }
  const src = path.join(path.dirname(findConfigPath()), 'home-redirect.html');
  fs.writeFileSync(src, redirectPage(homeTarget(readConfig())));
  const mounts = fs.readFileSync('/proc/mounts', 'utf8');
  if (!mounts.includes(' ' + entry.main + ' ')) {
    const r = await run('mount', ['--bind', src, entry.main]);
    if (r.err) { log('no-flash mount failed:', r.out.trim() || r.err.message); return false; }
  }
  redirectTarget = entry.main;
  // restart LG's home so its next start loads the no-flash page
  await luna(APPMGR + '/closeByAppId', { id: LG_HOME });
  log('no-flash mode on:', entry.main);
  return true;
}

async function unmountRedirect() {
  if (!redirectTarget) return unmountLeftRedirect();
  const r = await run('umount', [redirectTarget]);
  if (r.err) throw problem('could not unmount LG Home redirect: %s', r.out.trim() || r.err.message);
  log('no-flash mode off');
  redirectTarget = null;
  await luna(APPMGR + '/closeByAppId', { id: LG_HOME });
}

// A redirect an earlier run of the service left: an update stops the service without unmounting it (a
// reboot drops it), and this run may not use No Flash (Home Chooser came meanwhile, say). It's Home+'s by
// the page it shows: in /proc/self/mountinfo, the bind on top at LG home's page has Home+'s
// home-redirect.html for its root (the path in its file system). Anyone else's bind stays, and so does
// Home+'s under someone else's (umount takes the top one). One that won't unmount is said in the log, and
// tried again at the next change.
const unoctal = (s) => s.replace(/\\([0-7]{3})/g, (m, o) => String.fromCharCode(parseInt(o, 8)));
// A trial can only start on an untouched LG Home. A bind belonging to anyone else
// also prevents the trial, but must never be unmounted during normal cleanup.
async function leftRedirect(includeOthers = false) {
  if (!(await redirectAvailable())) return null;
  let table = '';
  try { table = fs.readFileSync('/proc/self/mountinfo', 'utf8'); } catch (e) { return null; }
  const main = lgHomeChecked.main;
  /* "36 25 179:12 /lib/homeplus/home-redirect.html <LG home's page> rw,relatime - ext4 /dev/... rw", in mount order */
  const top = table.split('\n').map((l) => l.split(' ')).filter((f) => f.length > 4 && unoctal(f[4]) === main).pop();
  return top && (includeOthers || path.basename(unoctal(top[3])) === 'home-redirect.html') ? main : null;
}

async function unmountLeft() {
  const target = await leftRedirect();
  if (!target) return;
  const r = await run('umount', [target]);
  if (r.err) return log('no-flash: the redirect an earlier run left stays mounted:', r.out.trim() || r.err.message);
  log('no-flash: unmounted the redirect an earlier run left on', target);
  await luna(APPMGR + '/closeByAppId', { id: LG_HOME }); /* (its next start loads its own page) */
}
/* one look at a time: at start, Home Chooser's word and the start's own can come together (LG's app list can
 * take seconds then), and two looks would unmount twice */
let leftUnmount = null;
function unmountLeftRedirect() {
  const done = () => { leftUnmount = null; };
  return leftUnmount || (leftUnmount = unmountLeft().then(done, (e) => { done(); log('no-flash:', e.message); }));
}

// Until the owner keeps a Home button change the config stays as it was. After a service
// restart applyHomeMode() removes any redirect the trial left behind.
let homeTrial = null, changingHome = false;
function clearTrial() {
  if (homeTrial) clearTimeout(homeTrial.timer);
  homeTrial = null;
}

// Home Chooser always takes priority, including when it arrives during a trial.
function homeMode(cfg) {
  if (homeChooser.installed()) return 'chooser';
  if (homeTrial) return homeTrial.mode;
  if (cfg.homeOverride === false || (!cfg.homeAsked && !cfg.homeMode)) return 'off';
  if (cfg.defaultHomeEnabled) return 'system';
  return cfg.homeMode || 'watch';
}

// The launcher's welcome steps are done (or skipped). Home+ before them asked only about the Home button: answered
// there, it counts as done, so an update doesn't welcome you again.
function onboarded(cfg) {
  return typeof cfg.onboarded === 'boolean' ? cfg.onboarded : !!cfg.homeAsked;
}

// Boot, a trial and a Home Chooser install can overlap. Never mount while a previous
// change is still releasing the key (or the other way around).
let applyingHome = Promise.resolve();
function applyHomeMode() {
  const result = applyingHome.then(applyCurrentHome);
  applyingHome = result.catch(() => {});
  return result;
}
async function applyCurrentHome() {
  if (uninstalling) return;
  if (homeMode(readConfig()) === 'redirect' && (await redirectAvailable())) {
    if (!(await mountRedirect())) log('no-flash unavailable; using watch mode');
  } else {
    await unmountRedirect();
  }
  const took = await applyKeyFilter(); /* (No Flash without the redirect: the key filter's) */
  if (took !== true) throw problem('the TV didn\'t take Home+\'s key filter: %s', took);
}
const homeModeTimer = setTimeout(() => applyHomeMode().catch((e) => log('home mode error', e.message)), 1500);

// ---- boot script: once elevated, the service links the one in its package into Homebrew
// Channel's init.d, so Homebrew Channel re-elevates and starts it at every boot. A link, not a
// copy (Homebrew Channel's rules): it goes with the package, and run-parts skips the dead link.

const APP_DIR = process.env.HOMEPLUS_APP_DIR || path.join(__dirname, '..', '..', 'applications', NATIVE_ID); /* tests: elsewhere */
const INITD_DIR = '/var/lib/webosbrew/init.d';
const INITD = path.join(process.env.HOMEPLUS_INITD_DIR || INITD_DIR, '50-homeplus'); /* tests: elsewhere */
const BOOT_LOG = path.join(path.dirname(INITD), '..', 'homeplus-boot.log'); /* the boot script's */
const bootHistory = require('./boot-history')({
  file: path.join(path.dirname(INITD), '..', 'homeplus-boots.log'), log, scriptFile: path.join(APP_DIR, 'init.d', '50-homeplus'),
  write: (file, text) => writeFileAtomic(file, text, 0o644),
  bootIdFile: process.env.HOMEPLUS_BOOT_ID_FILE, uptimeFile: process.env.HOMEPLUS_UPTIME_FILE /* tests: elsewhere */
});
if (isRoot()) bootHistory.start(pkg.version);

// ---- Home Chooser (service/home-chooser.js), installed beside Home+: what Home+ did to the Home button is
// undone (its LG Input Hook bind, Default Home App, No Flash, its key filter in Home Chooser's list), and
// Home+'s own takeovers stop (homeMode 'chooser'). Once it's removed, Home+ does again what it's set to.
const homeChooser = require('./home-chooser')({
  luna, log, appsDir: path.dirname(APP_DIR),
  releaseFile: process.env.HOMEPLUS_STARFISH_RELEASE || '/etc/starfish-release', /* tests: elsewhere */
  checkMs: Number(process.env.HOMEPLUS_HOME_CHOOSER_CHECK_MS) || 60000,
  onChange: async (installed) => {
    if (uninstalling) return;
    if (installed) {
      clearTrial();
      try { dropHomeBind(); } catch (e) { log('Home Chooser: LG Input Hook binds:', e.message); }
      if (readConfig().defaultHomeEnabled) await systemHome.setEnabled(false).catch((e) => log('Home Chooser: default Home:', e.message));
    }
    await applyHomeMode();
  }
});

const systemHome = require('./default-home')({
  luna, readConfig, writeConfig, configPath: findConfigPath, appDir: APP_DIR, initDir: path.dirname(INITD),
  stateDir: process.env.HOMEPLUS_DEFAULT_HOME_DIR || '/var/lib/webosbrew/homeplus-default-home',
  runtimeDir: process.env.HOMEPLUS_RUNTIME_DIR || '/tmp', isRoot, log,
  power: () => ({ on: tvOn, generation: powerGeneration }),
  suspend: async () => {
    const cfg = readConfig(); cfg.homeOverride = false; writeConfig(cfg);
    await unmountRedirect(); await applyKeyFilter();
  },
  resume: applyHomeMode
});
setTimeout(() => systemHome.recover().catch((e) => log('default Home recovery:', e.message)), 0);
register('startup', async (msg) => {
  try { /* (with Home Chooser, the TV opens what it would, and Home Chooser what the owner chose) */
    msg.respond(Object.assign({ returnValue: true }, homeChooser.installed() ? { launched: false } : await systemHome.startup()));
  } catch (e) { fail(msg, e.message); }
});

function installBootScript() {
  if (!isRoot() || uninstalling) return false;
  const script = path.join(APP_DIR, 'init.d', '50-homeplus');
  try {
    let have = null;
    try { have = fs.readlinkSync(INITD); } catch (e) { /* not there yet, or a copy */ }
    if (have === script) return true;
    if (!fs.existsSync(script)) { log('boot script: no', script); return false; }
    mkdirSync(path.dirname(INITD)); /* some ways of rooting never made it */
    remove.rmSync(INITD, { force: true }); /* the copy Home+ 0.11 and older made */
    fs.symlinkSync(script, INITD);
    log('boot script linked:', INITD, '->', script);
    return true;
  } catch (e) {
    log('boot script failed:', e.message);
    return false;
  }
}

function isRoot() { return !!(process.getuid && process.getuid() === 0); }
const bootScriptTimer = setTimeout(installBootScript, 2000);

// ---- Remove Home+: undo everything Home+ set up on the TV, then uninstall the package.

const INPUTHOOK_BINDS = process.env.HOMEPLUS_INPUTHOOK_BINDS || '/home/root/.config/lginputhook/keybinds.json'; /* tests: elsewhere */
const OUR_IDS = [NATIVE_ID, OLD_ID, 'com.atvlauncher.native', 'com.atvlauncher.app'];

// a key's bind that's Home+'s: the one Home+ makes there (OUR_BINDS), or one it turns into that
// (OLD_BINDS). Matched whole: a bind of yours that only mentions Home+ stays yours.
const ourBind = (b, key) => !!b && !!OUR_BINDS[key] &&
  ((b.action === OUR_BINDS[key].action && b.command === OUR_BINDS[key].command) || OLD_BINDS[key](b));

function dropHomeBind() {
  const binds = readBinds();
  if (!binds) throw new Error(tn("LG Input Hook's keybinds.json isn't valid JSON"));
  if (ourBind(binds[HOME_KEY], HOME_KEY)) {
    delete binds[HOME_KEY];
    writeBinds(binds);
  }
}

function dropInputhookBinds() {
  // lginputhook keybinds that are Home+'s are removed; other binds stay
  const binds = readBinds();
  if (!binds) throw new Error('keybinds.json isn\'t valid JSON: its binds were left alone');
  let n = 0;
  for (const [key, b] of Object.entries(binds)) {
    if (ourBind(b, key)) { delete binds[key]; n++; }
  }
  if (n) writeBinds(binds);
  return n;
}

// ---- The remote's Settings key (LG Input Hook's code 139): Home+'s Control Center while Home+
// is in front, else LG's Quick Settings. The hook runs settings-key.sh, which asks us.

const SETTINGS_KEY = '139';
const SETTINGS_KEY_SCRIPT = path.join(__dirname, 'settings-key.sh');

// ---- The remote's Input key (LG Input Hook's code 241, KEY_VIDEO_NEXT): the Control Center's inputs,
// in Home+ or over whatever's on screen, else LG's Input picker. The hook runs input-key.sh, which asks us.

const INPUT_KEY = '241';
const INPUT_KEY_SCRIPT = path.join(__dirname, 'input-key.sh');
const INPUT_PICKER = 'com.webos.app.quickinputpicker';
const QUICK_SETTINGS = 'com.webos.app.quicksettings';

// ---- Without LG Input Hook: Home+'s key filter in LG's compositor takes the same keys (service/keyfilter.js).
// The Settings and Input keys are Home+'s when its bind in LG Input Hook is, or config.json says so
// (settingsKey, inputKey: Settings' buttons, kept there for the key filter).

const KEY_PREFS = { [SETTINGS_KEY]: 'settingsKey', [INPUT_KEY]: 'inputKey' };
const FILTER_KEYS = { [SETTINGS_KEY]: 'settings', [INPUT_KEY]: 'input' }; /* (the key filter's names for them) */
// LG's Quick Settings or Input picker coming up by themselves as the compositor rebuilds its key filters,
// after a change to their list: closed again (service/reload-guard.js)
const reloadGuard = require('./reload-guard')({ luna, subscribe: (uri, params) => service.subscribe(uri, params), log });
const keyFilter = require('./keyfilter')({
  luna,
  subscribe: (uri, params) => service.subscribe(uri, params),
  log,
  dir: () => path.dirname(findConfigPath()),
  write: (file, text) => writeFileAtomic(file, text, 0o600), /* (its token is in it; the compositor runs as root) */
  api: `http://127.0.0.1:${IMAGE_PORT}/api/key`,
  token: () => keyToken(),
  appId: NATIVE_ID,
  lgHome: LG_HOME,
  rebuilt: (what) => reloadGuard.rebuilt(what)
});
if (isRoot()) reloadGuard.start(); /* (watching before the key filter's first change) */
if (isRoot()) keyFilter.start();
if (isRoot()) homeChooser.start(); /* (once the key filter is: Home Chooser there takes Home+'s out of its list) */

function keyOn(key, cfg = readConfig()) {
  const binds = readBinds();
  return (!!binds && ourBind(binds[key], key)) || cfg[KEY_PREFS[key]] === true;
}

// LG Input Hook's Home bind is Home+'s: the hook takes the key itself, as before No Flash was offered here
function hookHome() {
  const binds = readBinds();
  return !!binds && ourBind(binds[HOME_KEY], HOME_KEY);
}

// Home+'s key filter can be in the compositor's list: it has one, and it isn't Home Chooser's to keep
const keyFilterUsable = () => keyFilter.available() && !homeChooser.ownsKeyFilters();

// The keys the key filter takes: Home with No Flash where LG's home page can't be redirected, and Settings
// and Input while their buttons are Home+'s. None in a list that's Home Chooser's (Home+'s filter leaves it).
// Each time one of those may have changed: true, or why the TV didn't take it.
async function applyKeyFilter() {
  const cfg = readConfig();
  if (homeChooser.ownsKeyFilters()) return keyFilter.set({});
  return keyFilter.set({
    home: homeMode(cfg) === 'redirect' && !(await redirectAvailable()),
    settings: keyOn(SETTINGS_KEY, cfg),
    input: keyOn(INPUT_KEY, cfg)
  });
}

// LG Input Hook's binds ({} while it has none). null when the file can't be read or isn't JSON
// (its app may be writing it, or a comma's astray): then it's left as it is, never written over
// with only Home+'s binds in it
let bindsBad = ''; /* why, said once in the log */
function readBinds() {
  try {
    const binds = JSON.parse(fs.readFileSync(INPUTHOOK_BINDS, 'utf8'));
    if (!binds || typeof binds !== 'object' || Array.isArray(binds)) throw new Error('not an object of binds');
    bindsBad = '';
    return binds;
  } catch (e) {
    if (e.code === 'ENOENT') return {};
    if (bindsBad !== e.message) log('keybinds.json isn\'t valid JSON; leaving it alone:', e.message);
    bindsBad = e.message;
    return null;
  }
}

// LG Input Hook rereads the file whenever it changes, so it's written whole, as readable as it was
function writeBinds(binds) {
  let mode = 0o644;
  try { mode = fs.statSync(INPUTHOOK_BINDS).mode & 0o777; } catch (e) { /* a new file */ }
  writeFileAtomic(INPUTHOOK_BINDS, JSON.stringify(binds, null, 2), mode);
}

// ---- Home+'s binds outlive it when it's removed without Remove Home+ (from the Homebrew Channel,
// say). So each runs a small script beside LG Input Hook's binds, which outlives Home+ as they do:
// it checks that Home+ is still installed, by a file of its package (its folders can outlive it),
// and otherwise does what the key does without Home+. The binds themselves are plain commands: LG
// Input Hook runs one without a shell (on the C3, a bind starting with `[` or `{` did nothing).

const HOME_KEY = '773';
const HOME_SCRIPT = path.join(path.dirname(INPUTHOOK_BINDS), 'homeplus-home.sh');
const SETTINGS_SCRIPT = path.join(path.dirname(INPUTHOOK_BINDS), 'homeplus-settings.sh');
const INPUT_SCRIPT = path.join(path.dirname(INPUTHOOK_BINDS), 'homeplus-input.sh');
const lunaSend = (uri, params) => `luna-send -n 1 ${uri} '${JSON.stringify(params)}'`;
const KEY_SCRIPTS = {
  [HOME_SCRIPT]: `#!/bin/sh
# Home+'s Home button, run by LG Input Hook: Home+, or LG's home screen once Home+ is gone.
[ -f ${path.join(APP_DIR, 'appinfo.json')} ] && exec ${lunaSend(APPMGR + '/launch', { id: NATIVE_ID })}
exec ${lunaSend(APPMGR + '/launch', { id: LG_HOME })}
`,
  [SETTINGS_SCRIPT]: `#!/bin/sh
# Home+'s Settings button, run by LG Input Hook: Home+'s Control Center, or LG's Quick Settings once Home+ is gone.
[ -f ${SETTINGS_KEY_SCRIPT} ] && exec sh ${SETTINGS_KEY_SCRIPT}
exec ${lunaSend('luna://com.webos.service.systemUIManager/launch', { appId: 'com.webos.app.quicksettings' })}
`,
  [INPUT_SCRIPT]: `#!/bin/sh
# Home+'s Input button, run by LG Input Hook: Home+'s inputs, or LG's Input picker once Home+ is gone.
[ -f ${INPUT_KEY_SCRIPT} ] && exec sh ${INPUT_KEY_SCRIPT}
exec ${lunaSend('luna://com.webos.service.systemUIManager/launch', { appId: INPUT_PICKER })}
`
};
const OUR_BINDS = { /* Home: Home+, else LG's home screen. Settings, Input: our script, else LG's Quick Settings, Input picker */
  [HOME_KEY]: { action: 'exec', command: `sh ${HOME_SCRIPT}` },
  [SETTINGS_KEY]: { action: 'exec', command: `sh ${SETTINGS_SCRIPT}` },
  [INPUT_KEY]: { action: 'exec', command: `sh ${INPUT_SCRIPT}` }
};

function writeKeyScripts() {
  for (const [file, text] of Object.entries(KEY_SCRIPTS)) {
    let had = null;
    try { had = fs.readFileSync(file, 'utf8'); } catch (e) { /* not there yet */ }
    if (had !== text) writeFileAtomic(file, text, 0o755); /* (a key's bind runs it: never half of one) */
  }
}

// the binds Home+ turns into its own: the Home key's "Launch App: Home+", which LG Input Hook's app
// makes (Home+'s older ids too), and the Settings key's from Home+ 0.11, which ran its script itself
const OLD_BINDS = {
  [HOME_KEY]: (b) => b.action === 'launch' && OUR_IDS.includes(b.id),
  [SETTINGS_KEY]: (b) => b.action === 'exec' && b.command === `sh ${SETTINGS_KEY_SCRIPT}`,
  [INPUT_KEY]: () => false
};

function upgradeBinds() {
  const binds = readBinds();
  if (!binds) return; /* not JSON (being written, say): left alone */
  if (Object.entries(binds).some(([k, b]) => ourBind(b, k))) writeKeyScripts(); /* (an update may change them) */
  /* (not the Home key's while Home Chooser is installed: the button is Home Chooser's, so a bind made there for
   * Home+ isn't made Home+'s, and stays as it was made) */
  const keys = Object.keys(OLD_BINDS).filter((k) => binds[k] && OLD_BINDS[k](binds[k]) && !(k === HOME_KEY && homeChooser.installed()));
  if (!keys.length) return;
  for (const k of keys) binds[k] = OUR_BINDS[k];
  writeBinds(binds);
  log('LG Input Hook binds now work without Home+:', keys);
}

// at start, and whenever the binds change, so a Home bind just made in LG Input Hook's app is
// upgraded at once (the hook rereads the file by itself). LG Input Hook installed after the service
// started is looked for every minute (tests: HOMEPLUS_BINDS_RETRY_MS).
const BINDS_RETRY_MS = Number(process.env.HOMEPLUS_BINDS_RETRY_MS) || 60000;
let bindsTimer = null, bindsWatcher = null, bindsRetryTimer = null;
if (isRoot()) {
  const upgrade = () => {
    if (uninstalling) return;
    try { upgradeBinds(); } catch (e) { log('LG Input Hook binds:', e.message); }
    applyKeyFilter().catch((e) => log('key filter:', e.message)); /* (a key's bind may have come or gone) */
  };
  const watch = () => {
    if (uninstalling) return;
    try {
      bindsWatcher = fs.watch(path.dirname(INPUTHOOK_BINDS), { persistent: false }, () => {
        if (uninstalling) return;
        clearTimeout(bindsTimer);
        bindsTimer = setTimeout(upgrade, 500);
      });
      bindsWatcher.on('error', () => {});
    } catch (e) { /* no LG Input Hook (yet) */
      bindsRetryTimer = setTimeout(watch, BINDS_RETRY_MS);
      bindsRetryTimer.unref();
      return;
    }
    upgrade(); /* (binds it may have come with) */
  };
  watch();
}

// a key's button (the Settings or Input key's): LG Input Hook or Home+'s key filter is there to take the
// key, and it's Home+'s
function keyState(key) {
  const hook = fs.existsSync(path.dirname(INPUTHOOK_BINDS));
  /* without LG Input Hook, what the compositor's list has: a change configd didn't take isn't on */
  return { available: hook || keyFilterUsable(), on: keyOn(key) && (hook || keyFilter.takes(FILTER_KEYS[key])) };
}
const settingsKeyState = () => keyState(SETTINGS_KEY);

// kept in cfg (written here); then applyKeyFilter()
function setKeyBind(key, on, cfg = readConfig()) {
  const hook = fs.existsSync(path.dirname(INPUTHOOK_BINDS));
  if (!hook && !keyFilterUsable()) throw new Error(tn('LG Input Hook isn\'t installed'));
  if (hook) { /* its bind too: the hook takes the key before the compositor sees it */
    const binds = readBinds();
    if (!binds) throw new Error(tn('LG Input Hook\'s keybinds.json isn\'t valid JSON')); /* (Settings says so; the file stays as it is) */
    if (on) {
      writeKeyScripts();
      binds[key] = OUR_BINDS[key];
    }
    else if (ourBind(binds[key], key)) delete binds[key]; /* someone else's bind stays */
    writeBinds(binds);
  }
  cfg[KEY_PREFS[key]] = on;
  writeConfig(cfg);
  log(key === INPUT_KEY ? 'input key:' : 'settings key:', on ? 'Home+' : 'LG');
}

// The Settings key: Home+'s Control Center; the Input key: its inputs, on their own. In front of Home+
// the launcher opens its own; over anything else it's a system UI that LG's compositor runs
// (native/qml/), as it runs LG's Quick Settings, so the video underneath keeps playing. LG's Quick
// Settings (or Input picker) if that can't open. The Input key again, while it's open, turns it to its
// inputs, or closes it if they're on show; it's asked of the open panel, which keeps its frames.
async function remoteKey(key) {
  if (key !== 'settings' && key !== 'input') throw new Error(`not a key Home+ handles: ${key}`);
  reloadGuard.asked(key === 'input' ? INPUT_PICKER : QUICK_SETTINGS); /* (LG's, if it ends there, is the owner's) */
  if (lastForeground === NATIVE_ID) {
    emit(key === 'input' ? 'inputs' : 'controlCenter');
    return { opened: 'controlCenter' };
  }
  if (key === 'input' && overlay.isOpen()) {
    await overlay.againInput();
    return { opened: 'overlay' };
  }
  try {
    return { opened: (await overlay.open(key === 'input' ? 'inputs' : '')) ? 'overlay' : 'nothing' }; /* nothing: another app came to the front */
  } catch (e) {
    log('control center overlay:', e.message);
  }
  if (key === 'input') {
    await inputPicker();
    return { opened: 'inputPicker' };
  }
  await quickSettings();
  return { opened: 'quickSettings' };
}

function quickSettings() {
  reloadGuard.asked(QUICK_SETTINGS);
  return luna(SYSUI + '/launch', { appId: QUICK_SETTINGS });
}
function inputPicker() {
  reloadGuard.asked(INPUT_PICKER);
  return luna(SYSUI + '/launch', { appId: INPUT_PICKER });
}

const SYSUI = 'luna://com.webos.service.systemUIManager';

// ---- Events for the launcher: webOS gives a native app no way to hear from a service, so the
// launcher keeps a request open (GET /api/events), answered when something happens or after 15 s.

const listeners = new Set();
const UNHEARD_MS = 3000;
const UNHEARD_MAX = 64;
let unheard = []; /* events while the launcher had no request open (it sends the next at once) */

function emit(name) {
  if (!listeners.size) {
    const now = Date.now();
    unheard = unheard.filter((e) => now - e.at < UNHEARD_MS);
    if (unheard.length >= UNHEARD_MAX) unheard.splice(0, unheard.length - UNHEARD_MAX + 1);
    unheard.push({ name, at: now });
    return;
  }
  for (const res of listeners) sendJSON(res, 200, { events: [name] });
  listeners.clear();
}

function listen(req, res) {
  const recent = unheard.filter((e) => Date.now() - e.at < UNHEARD_MS).map((e) => e.name);
  unheard = [];
  if (recent.length) return sendJSON(res, 200, { events: recent });
  listeners.add(res);
  const t = setTimeout(() => { if (listeners.delete(res)) sendJSON(res, 200, { events: [] }); }, 15000);
  const done = () => { clearTimeout(t); listeners.delete(res); };
  res.on('finish', done); /* answered (Node 8 says only that: 'close' is for a hang-up there) */
  res.on('close', done);
}

const ELEVATION_ROOT = process.env.HOMEPLUS_ELEVATION_DIR || '/var/luna-service2-dev'; /* tests: elsewhere */

function dropElevation(ids = [NATIVE_ID, OLD_ID]) {
  // Homebrew Channel's elevation leaves per-service files under /var/luna-service2-dev
  let n = 0;
  try {
    for (const dir of fs.readdirSync(ELEVATION_ROOT)) {
      const d = path.join(ELEVATION_ROOT, dir);
      if (!fs.statSync(d).isDirectory()) continue;
      for (const f of fs.readdirSync(d)) {
        if (ids.some((id) => f.startsWith(id))) { remove.rmSync(path.join(d, f), { force: true }); n++; }
      }
    }
  } catch (e) { /* not elevated this way */ }
  return n;
}

function stopBackgroundSetup() {
  clearTimeout(homeModeTimer);
  clearTimeout(bootScriptTimer);
  clearTimeout(bindsTimer);
  clearTimeout(bindsRetryTimer);
  overlay.stop();
  if (bindsWatcher) {
    try { bindsWatcher.close(); } catch (e) { /* closed */ }
    bindsWatcher = null;
  }
}

async function finishUninstall() {
  if (lastForeground === NATIVE_ID) await luna(APPMGR + '/launch', { id: LG_HOME });
  await luna(APPMGR + '/closeByAppId', { id: NATIVE_ID });
  // Remove the package while still elevated: dropping our own elevation files and calling
  // ls-control scan-services beforehand revokes our permission to call dev/remove.
  const r = await luna('luna://com.webos.appInstallService/dev/remove', { id: NATIVE_ID });
  log('uninstall: remove package', r && r.returnValue === false ? r.errorText : 'requested');
  if (r && r.returnValue === false) return;
  const manifest = path.join(APP_DIR, 'appinfo.json');
  const waitMs = Number(process.env.HOMEPLUS_UNINSTALL_WAIT_MS) || 15000;
  const pollMs = Number(process.env.HOMEPLUS_UNINSTALL_POLL_MS) || 250;
  const until = Date.now() + waitMs;
  while (fs.existsSync(manifest) && Date.now() < until) {
    await new Promise((done) => setTimeout(done, pollMs).unref());
  }
  if (!fs.existsSync(manifest)) {
    const left = dropElevation([NATIVE_ID, OLD_ID]);
    if (left) {
      await run('ls-control', ['scan-services']);
      log('uninstall: cleaned up leftover elevation files:', left);
    }
  }
}

async function uninstall() {
  const steps = {};
  await systemHome.remove(); // failure to restore Home must stop removal, not strand the Home button
  steps.defaultHome = true;
  uninstalling = true;
  clearTrial();
  await applyingHome;
  clearWake();
  stopBackgroundSetup();
  await unmountRedirect().catch(() => {});
  steps.keyFilter = await keyFilter.remove().catch((e) => e.message); /* (out of the compositor's list; a reboot would do it too) */
  try {
    [INITD, BOOT_LOG, BOOT_LOG + '.1', bootHistory.file].forEach((f) => remove.rmSync(f, { force: true }));
    steps.bootScript = true;
  } catch (e) { steps.bootScript = e.message; }
  try { /* (binds left alone keep their scripts: they may run one) */
    steps.inputhookBinds = dropInputhookBinds();
    Object.keys(KEY_SCRIPTS).forEach((f) => remove.rmSync(f, { force: true }));
  } catch (e) { steps.inputhookBinds = e.message; }
  try { remove.rmSync(path.dirname(findConfigPath()), { recursive: true, force: true }); steps.settings = true; } catch (e) { steps.settings = e.message; }
  // Only drop the older package's elevation files now; our own stay until dev/remove has run.
  steps.elevationFiles = dropElevation([OLD_ID]);
  log('uninstall:', steps);
  // removing the package stops this service, so it goes last, after the reply is sent
  const delay = process.env.HOMEPLUS_UNINSTALL_DELAY_MS === undefined ? 800 : Number(process.env.HOMEPLUS_UNINSTALL_DELAY_MS);
  setTimeout(() => {
    finishUninstall().catch((e) => log('uninstall: finish failed:', e.message));
  }, Number.isFinite(delay) ? delay : 800).unref();
  return steps;
}

// When each app you opened was last in front. Recents lists only these, most recent first,
// like tvOS: webOS also runs apps nobody opened (preloaded for a quick start, or started
// again in the background after you closed them), and those stay out. Kept in /tmp, so a
// restarted service (an update) still knows them, and a reboot, which closes them, doesn't.
const RECENTS_FILE = process.env.HOMEPLUS_RECENTS_FILE || '/tmp/homeplus-recents.json';
const lastUsed = new Map((() => {
  try { return Object.entries(JSON.parse(tmp.read(RECENTS_FILE))); } catch (e) { return []; }
})());

function saveRecents() {
  const o = {};
  for (const [id, at] of lastUsed) o[id] = at;
  try { tmp.write(RECENTS_FILE, JSON.stringify(o)); } catch (e) { /* only for restarts */ }
}

async function onForeground(appId) {
  if (uninstalling) return;
  maybeHomeAfterWake(appId);
  if (!appId || appId === lastForeground) return;
  log('foreground', lastForeground || '-', '->', appId);
  lastForeground = appId;
  if (resumeRun && resumeRun.app === appId) resumeRun.seen = true;
  else if (resumeRun && resumeRun.seen) resumeRun = null; /* you left it: not wanted, even if you come back before it's ready */
  overlay.close();
  lastUsed.set(appId, Date.now());
  saveRecents();
  const cfg = readConfig();
  const target = homeTarget(cfg);
  if (appId === target) takeoverLanded = true;
  if (cfg.defaultHomeEnabled) return; // system Home handles Home; an explicit LG Home launch stays usable
  if (['off', 'chooser'].includes(homeMode(cfg))) return; // Home button left alone (fresh install, turned off, removed, or Home Chooser's)
  if (!homeApps(cfg).includes(appId)) return;
  if (redirectTarget) return; // the no-flash page already opens Home+
  await takeover(target, '');
}

function homeApps(cfg) {
  return Array.isArray(cfg.homeApps) && cfg.homeApps.length ? cfg.homeApps : DEFAULT_HOME_APPS;
}

async function takeover(target, why) {
  if (uninstalling) return;
  // If the launcher never came up after a takeover moments ago, don't keep retrying.
  if (!takeoverLanded && Date.now() - lastTakeover < 3000) return;
  lastTakeover = Date.now();
  takeoverLanded = false;
  const r = await luna(APPMGR + '/launch', { id: target });
  log('home takeover' + why + ' ->', target, r && r.returnValue === false ? r.errorText : 'ok');
}

// ---- Back to Home+ when an app quits. With no app in front, SAM's last-app handler brings up its idle app a
// second later (settingsservice's lastAppHandlerPolicy "idleApp": configd's profile.idleApp, LG's home), and only
// then did the watch above replace it: LG's home showed for a moment at every exit. Home+, waiting in the
// background, is launched as soon as the app in front has quit and nothing's there, and SAM finds it in front when
// its second is up. Not for an app sent to the background (LG's compositor brings back the app before it), nor
// when another app is on its way to the front (50 ms are left for one to say so), nor for Home+ itself (closed,
// or being removed), nor while the TV isn't on.

const QUIT_GRACE_MS = 50;
const coming = new Map(); /* apps SAM is starting or bringing back to the front, id -> when */
const quit = new Map(); /* apps that closed, id -> when */
let emptied = { app: '', at: 0 }; /* the app that left the front with nothing after it, and when */
let tvOn = true;
let powerState = '';
let powerGeneration = 0;
let wakeUntil = 0;
let homeBeforeStandby = false;
let wakeFromHome = false;
let wakeTimer = null;
let wakeGeneration = 0;
let wakePending = false;
let wakeDirect = false;
let wakeInput = '';

function clearWake() {
  wakeGeneration++;
  wakeUntil = 0;
  wakeFromHome = false;
  wakePending = false;
  wakeDirect = false;
  wakeInput = '';
  if (wakeTimer) clearTimeout(wakeTimer);
  wakeTimer = null;
}

function wakeIdle(appId) {
  return !appId || appId === LG_HOME || /^com\.webos\.app\.(livetv|hdmi[0-9]+)$/.exec(appId);
}

function wakeFallback(appId, cfg) {
  return (wakeFromHome && appId === 'com.webos.app.livetv') ||
    (cfg.defaultHomeEnabled === true && cfg.startupEnabled === true &&
      (appId === LG_HOME || (wakeDirect && wakeIdle(appId) &&
        (!/^com\.webos\.app\.hdmi[0-9]+$/.exec(appId) || !wakeInput || appId === wakeInput))));
}

function maybeHomeAfterWake(appId) {
  if (uninstalling || !wakeUntil || !tvOn) return;
  if (Date.now() > wakeUntil) return clearWake();
  const cfg = readConfig();
  if (/^com\.webos\.app\.hdmi[0-9]+$/.exec(appId)) {
    if (wakeInput && wakeInput !== appId) return clearWake();
    wakeInput = appId;
  }
  if (wakePending && appId !== homeTarget(cfg) && wakeIdle(appId)) return;
  if (!appId && !wakeDirect) return;
  if (appId === homeTarget(cfg) || !wakeFallback(appId, cfg) || ['off', 'chooser'].includes(homeMode(cfg))) return clearWake();
  if (wakeTimer) {
    if (lastForeground === appId) return;
    clearTimeout(wakeTimer);
  }
  wakeTimer = setTimeout(() => {
    wakeTimer = null;
    if (!wakeUntil || !tvOn || lastForeground !== appId) return;
    const cfg = readConfig();
    if (!wakeFallback(appId, cfg) || ['off', 'chooser'].includes(homeMode(cfg))) return clearWake();
    clearWake();
    takeover(homeTarget(cfg), ' (power on)').catch((e) => log('home wake failed', e.message));
  }, 650);
}

function onNoForeground() {
  const left = lastForeground;
  if (!left) return;
  log('foreground', left, '-> (none)');
  lastForeground = '';
  emptied = { app: left, at: Date.now() };
  maybeHomeAfterWake('');
  checkHomeAfterQuit();
}

function checkHomeAfterQuit() {
  /* Home+ itself won't be relaunched: clear a manual close before a queued standby event can remember it. */
  if (emptied.app === homeTarget(readConfig())) homeAfterQuit();
  else setTimeout(homeAfterQuit, QUIT_GRACE_MS);
}

/* (SAM says an app closed and the screen has no app, in either order) */
function homeAfterQuit() {
  const left = emptied.app, now = Date.now();
  if (!left || lastForeground || now - emptied.at > 900 || !(now - (quit.get(left) || 0) < 3000)) return;
  const cfg = readConfig();
  const target = homeTarget(cfg);
  if (left === target && !tvOn) return; /* standby still needs the recent Home+ foreground */
  emptied.app = '';
  if (uninstalling || left === target || homeApps(cfg).includes(left) || ['off', 'chooser'].includes(homeMode(cfg)) || redirectTarget || !tvOn) return;
  for (const [id, at] of coming) if (id !== target && now - at < 10000) return; /* (it'll be in front) */
  takeover(target, ` (${left} quit)`).catch((e) => log('home takeover failed', e.message));
}

const stremioServer = require('./stremio-server')({ luna, log });
const stremioOrigin = require('./stremio-origin')({ log, readConfig, writeConfig, luna });

// A Stremio card's title in Stremio Origin (Stremio's LG app can't be told what to play): OK opens it by the app's own
// link (/api/resume); Play From Beginning, paired, plays it through its receiver (playOnTV), as OK does in an app
// older than 1.2, which reads no link. A title is known by the last Continue Watching list (asked again for a service
// started since then); Trakt's own ids aren't Stremio's.
const stremioPlays = {
  async known(id) {
    if (!continued.has(id)) await apiContinue().catch((e) => log('continue failed', e.message));
    const it = continued.get(id);
    return it && !/^trakt-/.test(it.id) ? it : null;
  },
  async playOnTV(q, stillWanted) {
    const r = await stremioOrigin.play(continued.get(q.id), q.fromStart, stillWanted);
    if (!r.unpaired || !stillWanted()) return r.played;
    tellInstead(tr('Stremio Origin no longer knows Home+. Pair them again in Home+’s Settings → Accounts.'));
    return true; /* (said) */
  }
};
const PAIR_HINT = tn('Note the code at the top of the screen, then press Home and type it in Home+');
const PAIR_FAILED = {
  unreachable: tn('Stremio Origin didn’t answer Home+. Open it once, then try again.'),
  locked: tn('Stremio Origin takes no codes for a minute after three wrong ones. Try again then.')
};

function watchLife() {
  try {
    const sub = service.subscribe(APPMGR + '/getAppLifeEvents', { subscribe: true });
    stremioServer.check(); /* (each time it's subscribed: a Stremio that closed while it wasn't is caught up) */
    sub.on('response', (m) => {
      const p = m.payload || {};
      if (!p.appId) return;
      stremioServer.onLife(p.appId, p.event);
      if (p.event === 'close' || p.event === 'stop') {
        quit.set(p.appId, Date.now());
        if (p.appId === emptied.app) checkHomeAfterQuit();
      }
      if (p.event !== 'launch' && p.event !== 'splash') return coming.delete(p.appId);
      coming.set(p.appId, Date.now());
      // Home+ on its way back (the Home button, a takeover): the launcher, which only checks for that every
      // 100 ms while hidden, hears it now
      if (p.appId === NATIVE_ID && lastForeground !== NATIVE_ID) emit('wake');
    });
    sub.on('cancel', () => { log('app life subscription cancelled; retrying'); setTimeout(watchLife, 3000); });
  } catch (e) {
    log('app life watch failed', e.message);
    setTimeout(watchLife, 10000);
  }
}
watchLife();

function watchPower() {
  try {
    const sub = service.subscribe('luna://com.webos.service.tvpower/power/getPowerState', { subscribe: true });
    sub.on('response', (m) => {
      const p = m.payload || {};
      if (!p.state) return;
      const wasOn = tvOn;
      tvOn = p.state === 'Active' && !p.processing; /* (not turning off, nor its screen) */
      if (wasOn && !tvOn && powerState) powerGeneration++;
      const previous = powerState;
      if (p.state !== 'Active' || !p.processing) powerState = p.state;
      if (['Active Standby', 'Suspend', 'Power Off'].includes(p.state) &&
          !['Active Standby', 'Suspend', 'Power Off'].includes(previous)) {
        const target = homeTarget(readConfig());
        // webOS may clear the foreground just before reporting standby.
        homeBeforeStandby = lastForeground === target ||
          (!lastForeground && emptied.app === target && Date.now() - emptied.at < 2000);
        clearWake();
      }
      if (uninstalling || !tvOn || !['Active Standby', 'Suspend', 'Power Off'].includes(previous)) return;
      log('power wake', previous, '-> Active');
      const fromHome = homeBeforeStandby, cfg = readConfig();
      homeBeforeStandby = false;
      if (homeMode(cfg) === 'chooser') return; /* (Home Chooser's: what the TV wakes into is its to say) */
      // Some TVs wake straight into LG Home without resolving the default Home app.
      if (!fromHome && !(cfg.defaultHomeEnabled === true && cfg.startupEnabled === true)) return;
      wakeFromHome = fromHome;
      wakeUntil = Date.now() + 5000;
      const until = wakeUntil;
      if (cfg.defaultHomeEnabled === true && cfg.startupEnabled === true) {
        const generation = wakeGeneration;
        wakePending = true;
        wakeInput = /^com\.webos\.app\.hdmi[0-9]+$/.exec(lastForeground) ? lastForeground : '';
        systemHome.powerOnHome().then((direct) => {
          if (wakeGeneration !== generation || !wakeUntil || !tvOn) return;
          wakePending = false;
          wakeDirect = direct;
          if (wakeFallback(lastForeground, readConfig())) maybeHomeAfterWake(lastForeground);
        }).catch((e) => log('powerOnHome error:', e.message));
      }
      setTimeout(() => {
        if (wakeUntil === until && wakeFallback(lastForeground, readConfig())) maybeHomeAfterWake(lastForeground);
      }, 100);
      setTimeout(() => { if (wakeUntil === until) clearWake(); }, 5000);
    });
    sub.on('cancel', () => setTimeout(watchPower, 3000));
  } catch (e) {
    log('power watch failed', e.message);
    setTimeout(watchPower, 10000);
  }
}
watchPower();

function watchForeground() {
  try {
    const sub = service.subscribe(APPMGR + '/getForegroundAppInfo', { subscribe: true });
    sub.on('response', (m) => {
      const p = m.payload || {};
      const info = Array.isArray(p.foregroundAppInfo) ? p.foregroundAppInfo : null;
      if (p.appId === '' || (info && !info.length)) return onNoForeground(); /* (no app in front: one may have quit) */
      onForeground(p.appId || (info && info[0] && info[0].appId)).catch((e) => log('foreground error:', e.message));
    });
    sub.on('cancel', () => { log('foreground subscription cancelled; retrying'); setTimeout(watchForeground, 3000); });
  } catch (e) {
    log('foreground watch failed', e.message);
    setTimeout(watchForeground, 10000);
  }
}
watchForeground();

// A device turned on or off (an input plugged in or out, or what's plugged in renamed by CEC) while Home+ is up:
// with the inputs' row on, the launcher asks for its apps again (the event "apps"), so the row follows. eim says
// so to a subscriber; the first answer is how things are, so it says nothing.
const inputsBehind = require('./control').inputsBehind;
let inputsSeen = null;
function watchInputs() {
  try {
    const sub = service.subscribe('luna://com.webos.service.eim/getAllInputStatus', { subscribe: true });
    sub.on('response', (m) => {
      const p = m.payload || {};
      if (!Array.isArray(p.devices)) return;
      /* (what's behind a port changes there, not in hdmiPlugIn: a player behind an AV receiver turned on) */
      const now = p.devices.filter((d) => d.appId && d.hdmiPlugIn)
        .map((d) => [d.appId, d.label || '', d.spdProductDescription || ''].concat(inputsBehind(d).map((b) => b.appId + ':' + b.label)).join('\t')).join('\n');
      const changed = inputsSeen !== null && now !== inputsSeen;
      inputsSeen = now;
      if (changed) inputsChanged();
      if (changed && (readConfig().prefs || {}).inputsRow === true) { log('inputs changed'); emit('apps'); }
    });
    sub.on('cancel', () => { log('inputs subscription cancelled; retrying'); setTimeout(watchInputs, 10000); });
  } catch (e) {
    log('inputs watch failed', e.message);
    setTimeout(watchInputs, 30000);
  }
}
watchInputs();

register('setHomeOverride', async (msg) => {
  if (changingHome || homeTrial || uninstalling) return fail(msg, tr('A Home change is already in progress'));
  changingHome = true;
  try {
    let cfg = readConfig();
    const p = msg.payload || {};
    if (p.enabled === false || ['redirect', 'watch'].includes(p.mode)) {
      await systemHome.setEnabled(false); cfg = readConfig();
    }
    if (p.enabled === false) dropHomeBind();
    if (typeof p.enabled === 'boolean') cfg.homeOverride = p.enabled;
    if (Array.isArray(p.homeApps)) cfg.homeApps = p.homeApps.map(String);
    if (typeof p.target === 'string') cfg.homeTarget = p.target || undefined;
    if (['redirect', 'watch'].includes(p.mode)) cfg.homeMode = p.mode;
    writeConfig(cfg);
    // rebuild: the no-flash page has the target baked in
    await unmountRedirect();
    await applyHomeMode();
    msg.respond({ returnValue: true, enabled: cfg.homeOverride !== false, mode: homeMode(cfg),
      homeApps: cfg.homeApps || DEFAULT_HOME_APPS, target: cfg.homeTarget || 'auto', lastForeground });
  } catch (e) { fail(msg, e.message); }
  finally { changingHome = false; }
});

// ------------------------------------------------------------------ local JSON API
// Used by the native launcher, which can't speak Luna
// easily. Same rules as the image server: 127.0.0.1 only.

const HIDDEN_APPS = [NATIVE_ID, OLD_ID, 'com.webos.app.home',
  'com.webos.app.homeconnect', 'com.webos.app.voice'];

function hexColor(c) {
  const m = /^#?([0-9a-f]{6})$/i.exec(c || '');
  return m ? '#' + m[1].toLowerCase() : '';
}

// Stremio artwork is fetched through the service so the native app needn't do TLS.
// Only URLs that came back in our own Stremio results can be proxied.
// Bounded LRU map so weeks of TV uptime cannot leak memory while active shelf/continue/featured keys stay valid.
const REMOTE_IMAGES_MAX = Math.max(1, Number(process.env.HOMEPLUS_REMOTE_IMAGES_MAX) || 1024);
const remoteImages = new Map(); // key -> { url, fallback }
const imageKey = (url) => crypto.createHash('sha1').update(url).digest('hex').slice(0, 16);
function proxied(url, fallback = '') {
  if (!url) return '';
  const key = imageKey(fallback ? `${url}\0${fallback}` : url);
  if (remoteImages.has(key)) remoteImages.delete(key);
  remoteImages.set(key, { url, fallback });
  while (remoteImages.size > REMOTE_IMAGES_MAX) {
    remoteImages.delete(remoteImages.keys().next().value);
  }
  return `/img/${key}`;
}

// The pictures are kept on disk, so a title's picture is there at once the next time it's
// on show (the TV takes ~250 ms to download one). Up to 64 MB: the least recently shown go.
const IMAGE_CACHE_MAX = 64 * 1024 * 1024;
let imageDir = '', parts = 0, trimTimer = null;

// They come from Stremio's addons, your Jellyfin and Plex servers and TMDB, and the service runs as
// root, so it takes only so much: a picture up to 8 MB (TMDB's largest are about 3), from a server
// that keeps sending (15 s without a byte and it's given up) and is done within 30 s, its redirects
// included (one trickling in a byte at a time is given up then), redirected only to another web server
const IMAGE_MAX_BYTES = 8 * 1024 * 1024;
const IMAGE_TIMEOUT_MS = Number(process.env.HOMEPLUS_FETCH_TIMEOUT_MS) || 15000; /* tests: shorter */
const IMAGE_DEADLINE_MS = Number(process.env.HOMEPLUS_FETCH_DEADLINE_MS) || 30000; /* (the launcher's for it is 40 s) */

function imageCacheDir() {
  if (!imageDir) {
    imageDir = path.join(path.dirname(findConfigPath()), 'images');
    mkdirSync(imageDir, 0o700); /* what you watch: root's only */
  }
  return imageDir;
}

function sendImage(key, { url, fallback }, res, started = Date.now()) {
  const tryFallback = fallback && (() => {
    if (Date.now() - started >= IMAGE_DEADLINE_MS) return false;
    sendImage(imageKey(fallback), { url: fallback }, res, started);
    return true;
  });
  let file = '';
  try { file = path.join(imageCacheDir(), key); } catch (e) { /* no cache: straight from the internet */ }
  const download = () => fetchRemote(url, res, 0, file, started, tryFallback);
  if (!file) return download();
  fs.readFile(file, (err, buf) => {
    if (err || !buf.length) return download();
    const now = new Date();
    fs.utimes(file, now, now, () => {}); /* recently shown */
    res.writeHead(200, { 'Content-Type': buf[0] === 0x89 ? 'image/png' : 'image/jpeg', 'Content-Length': buf.length, 'Cache-Control': 'max-age=86400' });
    res.end(buf);
  });
}

// a downloaded picture goes into the cache once it has arrived whole; cut short (the server went,
// stopped sending, or sent too much), what came of it goes
function keepImage(up, file) {
  const part = `${file}.${++parts}.part`;
  const out = fs.createWriteStream(part, { mode: 0o600 });
  let ended = false, dropped = false;
  const drop = () => {
    if (dropped) return;
    dropped = true;
    out.destroy();
    out.once('close', () => fs.unlink(part, () => {})); /* (once closed: it may still have been opening) */
  };
  up.on('end', () => { ended = true; });
  up.on('aborted', drop);
  up.on('error', drop);
  up.on('close', () => { if (!ended) drop(); });
  out.on('error', drop);
  out.on('finish', () => {
    if (!ended || up.complete === false) return fs.unlink(part, () => {});
    fs.rename(part, file, () => trimImages());
  });
  up.pipe(out);
}

function trimImages() {
  if (trimTimer) return;
  trimTimer = setTimeout(() => {
    trimTimer = null;
    const files = [];
    let total = 0;
    try {
      for (const f of fs.readdirSync(imageDir)) {
        try {
          const st = fs.statSync(path.join(imageDir, f));
          files.push({ f, at: st.mtimeMs, size: st.size });
          total += st.size;
        } catch (e) { /* just went */ }
      }
      if (total <= IMAGE_CACHE_MAX) return;
      files.sort((a, b) => a.at - b.at);
      for (const x of files) {
        if (total <= IMAGE_CACHE_MAX * 0.8) break;
        remove.rmSync(path.join(imageDir, x.f), { force: true });
        total -= x.size;
      }
    } catch (e) {
      log('image cache:', e.message);
    }
  }, 10000);
}

// where a picture may come from: another web server, not this TV (its own services answer on
// 127.0.0.1); servers on the network stay allowed, as Jellyfin's and Plex's are. Checked for the
// first URL as for every redirect, as the URLs come from addons and servers. null: nowhere
const onTV = onThisTV;
/* (the tests' pictures, on a server of theirs on 127.0.0.1; HOMEPLUS_PREVIEW_ART_STRICT: not even those) */
const PREVIEW_ART = !process.env.HOMEPLUS_PREVIEW_ART_STRICT && process.env.HOMEPLUS_PREVIEW_ART;
function pictureURL(location, from, first) {
  let u;
  try { u = new URL(location, from); } catch (e) { return null; }
  const host = u.hostname.replace(/^\[|\]$/g, '').replace(/\.$/, '').toLowerCase(); /* (the URL has made 127.1 and the like 127.0.0.1) */
  const ours = first && PREVIEW_ART && u.href.startsWith(PREVIEW_ART + '/');
  return (u.protocol === 'http:' || u.protocol === 'https:') && (ours || !onTV(host)) ? u.toString() : null;
}

// and a name that turns out to be the TV (127.0.0.1.nip.io and the like) is refused when it's looked up
function lookupOffTV(hostname, opts, cb) {
  dns.lookup(hostname, opts, (err, addr, family) => {
    if (err) return cb(err);
    const all = Array.isArray(addr) ? addr : [{ address: addr, family }];
    if (all.some((a) => onTV(String(a.address).toLowerCase()))) return cb(Object.assign(new Error(`${hostname} is the TV itself`), { code: 'EACCES' }));
    cb(null, addr, family);
  });
}

function fetchRemote(url, res, depth, file, started, tryFallback) {
  function failed(status) {
    if (tryFallback && tryFallback()) return;
    res.writeHead(status);
    res.end();
  }
  let u = depth === 0 ? pictureURL(url, undefined, true) : url;
  if (!u) log('image: a picture from the TV itself, or not from a web server, refused');
  try { u = u && new URL(u); } catch (e) { u = null; }
  const mod = u && u.protocol === 'https:' ? https : u && u.protocol === 'http:' ? http : null;
  if (!mod) return failed(404);
  let answered = false; /* a response came: its end says how it went */
  const req = mod.get(requestOptions(u, { timeout: IMAGE_TIMEOUT_MS, lookup: lookupOffTV }), (up) => {
    answered = true;
    up.on('error', () => {}); /* (cut short: 'close' below sees to it) */
    if (up.statusCode >= 300 && up.statusCode < 400 && up.headers.location && depth < 4) {
      up.resume();
      const next = pictureURL(up.headers.location, url, false);
      if (next) return fetchRemote(next, res, depth + 1, file, started, tryFallback);
      log('image: a redirect to the TV itself, or not to a web server, refused');
      return failed(502);
    }
    if (up.statusCode !== 200) { up.resume(); return failed(404); }
    if (Number(up.headers['content-length']) > IMAGE_MAX_BYTES) { /* too big to take */
      up.destroy();
      return failed(502);
    }
    res.writeHead(200, { 'Content-Type': up.headers['content-type'] || 'image/jpeg', 'Cache-Control': 'max-age=86400' });
    let got = 0, ended = false;
    up.on('data', (c) => { if ((got += c.length) > IMAGE_MAX_BYTES) up.destroy(); }); /* too big after all: not kept */
    // Node 12 can emit 'end' after 'aborted', before 'close': stop the pipe before that end
    // can finish a partial image as a whole response (or leave its socket open for another one).
    up.on('aborted', () => res.destroy());
    up.on('end', () => { ended = true; });
    up.on('close', () => { if (!ended || up.complete === false) res.destroy(); }); /* cut short: so is the launcher's */
    // The launcher hung up (it dropped the picture: the Top Shelf moved on): it still comes into the cache, there
    // the next time it's on show; with no cache to keep it in, its download stops
    res.on('close', () => { if (!ended && !file) up.destroy(); });
    up.pipe(res);
    if (file) keepImage(up, file);
  });
  req.on('timeout', () => req.destroy(new Error('timed out'))); /* the server stopped sending */
  /* too long in all: cut short as when it stops sending (a redirect goes on with what's left) */
  const late = setTimeout(() => req.destroy(new Error('took too long')), Math.max(0, started + IMAGE_DEADLINE_MS - Date.now()));
  /* (Node 8 sends no 'close' after a whole response, only 'end') */
  req.on('response', (up) => { up.on('end', () => clearTimeout(late)); up.on('close', () => clearTimeout(late)); });
  req.on('error', () => {
    clearTimeout(late);
    if (answered) return;
    answered = true;
    failed(502);
  });
}

// ------------------------------------------------------------------ API access
// The service runs as root and listens on 127.0.0.1, where any other app, or a
// web page through DNS rebinding, could reach it. So only the launcher may use
// it: each request needs this per-start token, which is written into the
// launcher's own folder (other apps are jailed and can't read it), and requests
// from a browser (an Origin header) or for a non-loopback host are refused.
const crypto = require('crypto');
const TOKEN = crypto.randomBytes(24).toString('hex');

// A file the launcher reads, in its folder (standIn: where the preview and the tests have it instead). True
// once it's written somewhere.
function writeForLauncher(name, standIn, text) {
  const files = [path.join(__dirname, '..', '..', 'applications', NATIVE_ID, name), standIn];
  let written = 0;
  for (const f of files.filter(Boolean)) {
    /* written beside it, then renamed over it: a link put in its place is replaced, never followed (as root) */
    const part = `${f}.${process.pid}.part`;
    try {
      remove.rmSync(part, { force: true });
      const fd = fs.openSync(part, fs.constants.O_WRONLY | fs.constants.O_CREAT | fs.constants.O_EXCL | (fs.constants.O_NOFOLLOW || 0), 0o644);
      try { fs.writeSync(fd, text); fs.fchmodSync(fd, 0o644); } finally { fs.closeSync(fd); } /* (the launcher reads it: not root) */
      fs.renameSync(part, f);
      written++;
    } catch (e) { remove.rmSync(part, { force: true }); /* not installed there, or not root yet */ }
  }
  return written > 0;
}
const writeToken = () => writeForLauncher('api-token', process.env.HOMEPLUS_TOKEN_FILE, TOKEN);
let tokenWritten = writeToken();

// The language Home+'s texts are in (service/lang.js): the one picked in Settings (`language` in config.json: the
// tag of a file in the app's assets/locales, HOMEPLUS_LOCALES_DIR: elsewhere, or "en"), else the one the TV's menu
// language gives ("auto", or nothing there), where a native speaker has checked it; else English. Its tag is
// written beside the token, as the token is and when it is: the launcher reads it before it makes its first text
// (lang.c: lang_start), which is before it can ask.
const LOCALES_DIR = process.env.HOMEPLUS_LOCALES_DIR || path.join(APP_DIR, 'assets', 'locales');
const writeLanguage = () => writeForLauncher('language', process.env.HOMEPLUS_LANGUAGE_FILE, lang.tag());
let tvLanguage = ''; /* the TV's menu language as it says it ("de-DE"): nothing until it has (watchLanguage) */
let noFileSaid = ''; /* the pick the log last said has no file */
function languagePicked() {
  const picked = readConfig().language;
  return typeof picked === 'string' && picked ? picked : 'auto';
}
// Uses the language that's due now, and writes it for the launcher. True if it's another than before.
function useLanguage() {
  const picked = languagePicked(), before = lang.tag();
  const wanted = lang.choose(picked, tvLanguage, lang.languages(LOCALES_DIR));
  if (picked !== 'auto' && picked !== wanted && picked !== noFileSaid) {
    noFileSaid = picked;
    log('language', picked, 'has no file that can be used:', wanted === 'en' ? 'English' : wanted);
  }
  if (wanted !== before) lang.use(wanted, LOCALES_DIR);
  writeLanguage();
  return lang.tag() !== before;
}
useLanguage();

// Another language than before (the TV's changed, or the pick in Settings): TMDB's titles are asked for again,
// and the launcher is told, which then asks again for all it shows (an event it misses is made up when it next
// asks for its data: /api/language).
function languageChanged() {
  log('Home+ is in', lang.tag(), 'now');
  tmdb.forget();
  emit('language');
}

// The TV's menu language, now and whenever it changes: LG's settingsservice says localeInfo.locales.UI, a tag
// such as "de-DE". A TV that doesn't say leaves Automatic at English.
let languageRefused = false;
function watchLanguage() {
  if (uninstalling) return;
  try {
    const sub = service.subscribe('luna://com.webos.settingsservice/getSystemSettings', { keys: ['localeInfo'], subscribe: true });
    sub.on('response', (m) => {
      if (uninstalling) return;
      const p = m.payload || {};
      const info = p.settings && p.settings.localeInfo;
      const ui = info && info.locales && info.locales.UI;
      if (typeof ui !== 'string' || !ui) {
        if (p.returnValue === false && !languageRefused) log('the TV didn\'t say which language it\'s in:', p.errorText || 'no reason given');
        languageRefused = languageRefused || p.returnValue === false; /* (said once) */
        return;
      }
      if (ui === tvLanguage) return;
      tvLanguage = ui;
      log('the TV is in', ui);
      if (useLanguage()) languageChanged();
      else if (languageState().offer) emit('language');
    });
    sub.on('cancel', () => {
      if (uninstalling) return;
      log('the TV\'s language: subscription cancelled; retrying');
      setTimeout(watchLanguage, 3000);
    });
  } catch (e) {
    if (uninstalling) return;
    log('the TV\'s language: watch failed', e.message);
    setTimeout(watchLanguage, 10000);
  }
}
watchLanguage();

// Settings → General → Language: the language in use, what's picked ("auto": the TV's), the TV's own, the
// languages there are (English among them), and a draft matching the TV's language when it hasn't been offered yet.
function languageState() {
  const cfg = readConfig(), list = lang.languages(LOCALES_DIR), picked = languagePicked();
  const choice = list.some((l) => l.tag === picked) ? picked : 'auto';
  const offered = lang.offer(choice, tvLanguage, list, !!cfg.languageOffered);
  const state = {
    language: lang.tag(), choice, tv: tvLanguage,
    languages: list.map((l) => ({ tag: l.tag, name: l.name, status: l.status }))
  };
  if (offered) state.offer = { tag: offered.tag, name: offered.name };
  return state;
}
// {"language": "auto"}, or the tag of one of those languages: picked; {"offered": true} alone declines the one-time offer.
function setLanguage(b) {
  const cfg = readConfig();
  if (b && b.offered === true && b.language === undefined) {
    cfg.languageOffered = true;
    writeConfig(cfg);
    return;
  }
  const picked = b && b.language;
  if (picked !== 'auto' && !lang.languages(LOCALES_DIR).some((l) => l.tag === picked)) throw new Error('no such language');
  cfg.language = picked;
  if (picked !== 'auto' || b.offered === true) cfg.languageOffered = true;
  writeConfig(cfg);
  if (useLanguage()) languageChanged();
}

// The key filter's own token (service/keyfilter.js), good for POST /api/key only: the remote's Settings
// and Input keys. It's in the filter's file, which the compositor reads as root. Kept beside config.json
// (root's alone), so a restart writes the same filter: one under a new name is a change to the
// compositor's list, which rebuilds its filters (service/reload-guard.js).
let KEY_TOKEN = '';
function keyToken() {
  if (KEY_TOKEN) return KEY_TOKEN;
  const file = path.join(path.dirname(findConfigPath()), 'key-token');
  try {
    const kept = fs.readFileSync(file, 'utf8').trim();
    if (/^[0-9a-f]{48}$/.test(kept)) return (KEY_TOKEN = kept);
  } catch (e) { /* none yet */ }
  const made = crypto.randomBytes(24).toString('hex');
  try { writeFileAtomic(file, made, 0o600); } catch (e) { log('key filter: its token not kept:', e.message); }
  return (KEY_TOKEN = made);
}

const tokenIs = (req, want) => {
  const got = Buffer.from(String(req.headers['x-homeplus-token'] || '')), w = Buffer.from(want);
  return w.length > 0 && got.length === w.length && crypto.timingSafeEqual(got, w);
};

function isLocalHost(req) {
  return /^(127\.0\.0\.1|localhost)(:\d+)?$/.test(String(req.headers.host || ''));
}

function allowed(req) {
  if (!isLocalHost(req)) return false;
  if (req.headers.origin) return false;
  if (tokenIs(req, TOKEN)) return true;
  return req.method === 'POST' && req.url === '/api/key' && tokenIs(req, keyToken()); /* (the key filter's) */
}

function sendJSON(res, code, obj) {
  const body = JSON.stringify(obj);
  res.writeHead(code, { 'Content-Type': 'application/json', 'Content-Length': Buffer.byteLength(body) });
  res.end(body);
}

function readBody(req) {
  return new Promise((resolve) => {
    let buf = '', settled = false;
    const done = (v) => { if (!settled) { settled = true; resolve(v); } };
    req.setEncoding('utf8');
    req.on('data', (c) => { if (buf.length < 65536) buf += c; });
    req.on('end', () => { try { done(JSON.parse(buf || '{}')); } catch (e) { done({}); } });
    req.on('aborted', () => done({}));
    req.on('error', () => done({}));
  });
}

// Apps you can delete from the TV (like tvOS's Delete App): those webOS says can be removed, but
// not what roots the TV (Homebrew Channel, and LG Input Hook) or Home+ itself (Remove Home+ first
// undoes what it set up).
const KEEP_APPS = ['org.webosbrew.hbchannel', 'org.webosbrew.inputhook', NATIVE_ID];
const deletable = (a) => a.removable === true && !a.systemApp && !KEEP_APPS.includes(a.id);

// Deletes an app as LG's home does: a store app by removing its launch point (webOS then uninstalls
// it), a developer one with appInstallService's dev/remove. It leaves Recents too.
async function deleteApp(id) {
  const a = (((await listApps()) || {}).apps || []).find((x) => x.id === id);
  if (!a || !deletable(a)) throw problem('%s can\'t be deleted', a ? a.title || id : id);
  const dev = String(a.folderPath || '').startsWith('/media/developer/');
  const r = dev ? await luna('luna://com.webos.appInstallService/dev/remove', { id })
    : await luna(APPMGR + '/removeLaunchPoint', { launchPointId: `${id}_default` });
  if (!r || r.returnValue === false) throw new Error((r && r.errorText) || tn('the TV didn\'t delete it'));
  log('deleted', id, dev ? '(developer app)' : '');
  lastUsed.delete(id);
  saveRecents();
  return { returnValue: true, deleted: id };
}

// Live TV and the inputs with something plugged in now (the Control Center's Inputs), for the row of capsules
// above the dock (`input: true`, first in the list; webOS lists them as apps, Live TV with visible false): LG's
// name, or what's plugged in when CEC names it ("PS5", one behind an AV receiver too), and the one in front last (`active`, its green dot).
// Settings -> Display -> Inputs Row (prefs.inputsRow, off unless true) shows the row in the launcher; while it's off,
// an input webOS lists as an app to show (`listed`: an HDMI input, not Live TV) is a tile, as before the row.
// Its icon is the app's, for Recents (apiRunning lists what's open from this list).
// apps: those the launcher is given
function inputEntries(list, last, apps) {
  const port = (id) => String(id).split('#')[0];
  let active = '', at = 0; /* the port used last (a device behind one opens its port's app) */
  for (const d of list) if ((lastUsed.get(port(d.appId)) || 0) > at) { active = port(d.appId); at = lastUsed.get(active); }
  const inUse = (d) => d.appId.indexOf('#') > 0 && d.appId.split('#')[1] === String(last[port(d.appId)]);
  /* a device behind another on the port (a player behind an AV receiver) is a capsule of its own, after the port's
   * (the Control Center's list: "<port's app>#<CEC uniqueId>#<physical address>", which /api/launch opens on that device) */
  return list.map((d) => {
    const p = port(d.appId), e = images[p] || {}, place = apps.findIndex((a) => a.id === d.appId), app = apps[place];
    const behind = d.appId !== p, used = list.some((b) => port(b.appId) === p && inUse(b));
    const receiver = !behind && list.some((b) => b.appId !== p && port(b.appId) === p);
    return {
      id: d.appId,
      /* one name a capsule: what's plugged in, else LG's name for the port. A port with devices behind it keeps LG's:
       * the signal's name is then the device's in use (a PS5 behind a soundbar, on the C3), which has its own capsule */
      title: (!behind && !receiver && d.device) || d.label,
      device: '',
      icon: e.icon && e.icon.length ? `/icon/${encodeURIComponent(p)}` : '',
      art: app && e.art && e.art.length ? `/art/${encodeURIComponent(p)}` : '',
      color: app ? hexColor(app.iconColor) || hexColor(app.bgColor) : '',
      removable: false,
      input: true,
      listed: place >= 0,
      place, /* where its app is in the list while nothing's plugged in: the launcher keeps it there, and its pictures */
      active: p === active && (behind ? inUse(d) : !used) /* the green dot: on the device behind, while it's the one in use */
    };
  });
}

// eim's answer is waited for this long at most: the apps don't wait on the inputs (an input missing from the row
// for a moment comes back with the next change, which the watch sends as "apps")
const INPUTS_WAIT_MS = 2000;

// An answer of eim's that came after its wait: kept for the next /api/apps, which takes it without asking eim
// again (asking again could be slow again, and its answer would ask for the apps again, and so on). The one call
// still under way is shared, so a request while it waits starts no other. A change in the inputs (watchInputs) makes
// both old: the request made for it asks eim anew, and what the older call says late is dropped.
let inputsKept = null, inputsAsking = null;
function inputsChanged() { inputsKept = inputsAsking = null; }
function askInputs(listed) {
  if (!inputsAsking) {
    const asking = control.inputs(listed.catch(() => null))
      .catch((e) => { log('inputs:', e.message); return null; })
      .then((v) => {
        const current = inputsAsking === asking;
        if (current) inputsAsking = null;
        return v && Object.assign(v, { current });
      });
    inputsAsking = asking;
  }
  return inputsAsking;
}

async function apiApps() {
  const listed = listApps();
  /* with the inputs' row off (the default), the list is as it was before the row: no inputs, no eim */
  const row = (readConfig().prefs || {}).inputsRow === true;
  let wait = null, late = false, inputs = Promise.resolve(null);
  if (row && inputsKept && Date.now() - inputsKept.at < 10000) { inputs = Promise.resolve(inputsKept.v); inputsKept = null; }
  else if (row) {
    const asked = askInputs(listed);
    inputs = Promise.race([asked, /* (the inputs' status alongside, from the same app list) */
      new Promise((resolve) => {
        wait = setTimeout(() => {
          late = true;
          log('inputs: no answer from eim in time');
          resolve(null);
        }, INPUTS_WAIT_MS);
      })
    ]);
    /* eim answered after all: the launcher asks again, and gets this answer; nothing after a timeout or a refusal
     * (one within the wait still gives its list: Live TV, which is from the app list) */
    asked.then((v) => { if (late && v && v.answered && v.current) { inputsKept = { v, at: Date.now() }; emit('apps'); } });
  }
  const [r, inp] = await Promise.all([listed, inputs]);
  clearTimeout(wait);
  if (!r || !Array.isArray(r.apps)) throw new Error(`the TV didn't list its apps: ${(r && r.errorText) || 'no answer'}`); /* (not an empty list) */
  /* (no apps listed is no list: the launcher keeps asking, inputs or not) */
  const apps = r.apps.filter((a) => a.visible !== false && !HIDDEN_APPS.includes(a.id) && !a.id.startsWith('com.atvlauncher.')); // and the pre-1.0 Home+ packages
  const entries = r.apps.length && inp ? inputEntries(inp.list.filter((d) => d.plugged), inp.last, apps) : [];
  return entries.concat(apps
    .filter((a) => !entries.some((d) => d.id === a.id)) /* (in their own row) */
    .map((a) => {
      const e = images[a.id] || {};
      return {
        id: a.id,
        title: a.title || a.id,
        icon: e.icon && e.icon.length ? `/icon/${encodeURIComponent(a.id)}` : '',
        art: e.art && e.art.length ? `/art/${encodeURIComponent(a.id)}` : '',
        color: hexColor(a.iconColor) || hexColor(a.bgColor),
        removable: deletable(a)
      };
    }));
}

const trakt = require('./trakt')({ readConfig, writeConfig, log });
// New videos from the owner's YouTube subscriptions, for YouTube's Top Shelf (their own Google client)
const youtube = require('./youtube')({ readConfig, writeConfig, log, emit });
youtube.start();

// The TV's store country (LG's, which matches the apps it offers): TMDB's region.
let tvCountry = null;
async function tvRegion() {
  if (tvCountry === null) {
    const r = await luna('luna://com.webos.settingsservice/getSystemSettings', { category: 'option', keys: ['smartServiceCountryCode2'] });
    tvCountry = (r && r.settings && r.settings.smartServiceCountryCode2) || '';
  }
  return tvCountry;
}
const tmdb = require('./tmdb')({ readConfig, writeConfig, log, region: tvRegion });
const artworkFallback = require('./artwork-fallback')({ log });
const recommendations = require('./recommendations')({ luna, tmdb, artworkFallback, log });
// Media servers: each one's Continue Watching shows in its own app's Top Shelf.
const media = {
  jellyfin: require('./jellyfin')({ readConfig, writeConfig, log, version: pkg.version }),
  plex: require('./plex')({ readConfig, writeConfig, log, version: pkg.version }),
  emby: require('./emby')({ readConfig, writeConfig, log, version: pkg.version })
};
// TMDB's key, Trakt's and YouTube's clients, a manual Jellyfin server address, and Emby's sign-in, entered on a phone: a page on the local network while the launcher shows its QR code
// A picture of the owner's own, behind apps that have no artwork and behind the apps below the first row: sent from
// a phone, through the keys page
const wallpaper = require('./wallpaper')({ dir: () => path.dirname(findConfigPath()), writeFile: writeFileAtomic, log, changed: () => emit('wallpaper') });
const keysPage = require('./keys')({ tmdb, trakt, youtube, jellyfin: media.jellyfin, emby: media.emby, wallpaper, log, emit });
const about = require('./about')({ version: pkg.version, language: lang.tag });
const ambient = require('./ambient')({ luna, log });
const inputLaunch = require('./control').inputLaunch;
const control = require('./control')({ luna, log, readConfig, writeConfig, extra: ambient }); /* the Control Center's TV controls, and ambient light (HyperHDR, PicCap) */
const picCapture = ambient.find((c) => c.id === 'screenCapture'); /* Blur Over Video pauses it */

// An app's own clickable recommendations, or TMDB's popular/trending fallback,
// for its Top Shelf (pictures through us). Recommendations the owner hid (hold OK on the app's tile:
// prefs.hiddenRecommendations, their apps' ids) give way to that fallback, as for an app that publishes none.
// YouTube's, for one, look like a list for the TV's store country, not the owner's (on the C3 their
// pictures are LG's, under homeprv/youtube.leanback.v4/IT/, and they're music videos for Italy): signed in
// to YouTube (youtube.js), its Top Shelf has the owner's subscriptions instead.
async function apiFeatured(id) {
  if (!titles[id]) await listApps();
  const prefs = readConfig().prefs || {};
  /* an app with no artwork of its own: what's trending, unless there's a wallpaper to show behind it instead
   * (Settings -> Display & OLED -> Apps Without Artwork says which) */
  const hasArt = !!(images[id] && images[id].art && images[id].art.length) ||
    (wallpaper.status().set && prefs.appsWithoutArtwork !== 'trending');
  const detailsEnabled = prefs.topShelfDetails !== 'off';
  const own = !(Array.isArray(prefs.hiddenRecommendations) && prefs.hiddenRecommendations.indexOf(id) >= 0);
  const f = await youtube.featured(id) || (own && await recommendations.featured(id, titles[id], detailsEnabled)) ||
    await tmdb.featured(titles[id] ? { id, title: titles[id] } : null, hasArt);
  return { kind: f.kind, provider: f.provider, items: f.items.map(({ backgroundFallback, ...it }) =>
    Object.assign(it, { background: proxied(it.background, backgroundFallback), logo: proxied(it.logo) })) };
}

// Continue Watching from every connected source: Stremio's library and Trakt's
// paused playback, newest first. Stremio scrobbles to Trakt too, so the same
// title can come from both; keep whichever was watched most recently.
// One media server's row (artwork through the service: its URLs carry tokens).
async function apiMediaContinue(source) {
  const m = media[source];
  let items = [];
  try { items = await m.items(); } catch (e) { log(source, 'continue failed', e.message); }
  items = items.map((it) => Object.assign({}, it, { background: proxied(it.background), thumbnail: proxied(it.thumbnail), logo: proxied(it.logo) }));
  return { source, connected: m.status().connected, items };
}

async function apiContinue() {
  const cfg = readConfig();
  const sources = [];
  if (cfg.stremioAuthKey) {
    sources.push((async () => {
      if (!cache.items || Date.now() - cache.at > CACHE_MS) {
        try {
          const list = await continueWatching(cfg.stremioAuthKey);
          if (readConfig().stremioAuthKey !== cfg.stremioAuthKey) return []; /* signed out (or in as another) meanwhile: not kept */
          cache = { at: Date.now(), items: list };
        } catch (e) { /* an outage doesn't empty the shelf: the last list stays, and we try again in a minute */
          if (!cache.items) throw e;
          log('stremio: refresh failed, keeping the last list:', e.message);
          cache.at = Date.now() - CACHE_MS + 60 * 1000;
        }
      }
      return cache.items.map((it) => Object.assign({ source: 'stremio' }, it));
    })());
  }
  sources.push(trakt.playback());
  const lists = await Promise.all(sources.map((p) => p.catch((e) => { log('continue source failed', e.message); return []; })));
  const byId = new Map();
  for (const it of [].concat(...lists)) {
    const prev = byId.get(it.id);
    if (!prev || String(it.lastWatched) > String(prev.lastWatched)) byId.set(it.id, it);
  }
  const selected = sortStable([...byId.values()], (a, b) => String(b.lastWatched).localeCompare(String(a.lastWatched))).slice(0, 16);
  continued = new Map(selected.map((it) => [it.id, it]));
  const items = await Promise.all(selected.map(async (it) => {
    const details = cfg.prefs && cfg.prefs.topShelfDetails === 'off' ? null : await tmdb.detailsByImdb(it.id, it.type);
    return Object.assign({}, it, details || {}, {
      background: proxied(it.background), thumbnail: proxied(it.thumbnail), logo: proxied(it.logo), poster: proxied(it.poster)
    });
  }));
  const t = trakt.status();
  return {
    source: 'stremio', connected: !!cfg.stremioAuthKey || t.connected, stremio: !!cfg.stremioAuthKey, trakt: t, items,
    jellyfin: media.jellyfin.status(), plex: media.plex.status(), emby: media.emby.status(), tmdb: tmdb.status(), youtube: youtube.status(), // for Settings -> Accounts
    stremioOrigin: stremioOrigin.status() // (and whether OK on a card plays it there)
  };
}

// ---- settings apps for the native Control Center (no inputs: the remote's Input key has LG's own menu)

const SETTINGS_APPS = [
  ['com.palm.app.settings', tn('All Settings')],
  ['com.webos.app.quicksettings', tn('Quick Settings')],
  ['com.webos.app.picturesettings', tn('Picture')],
  ['com.webos.app.soundsettings', tn('Sound')],
  ['com.webos.app.inputmgr', tn('Input Manager')]
];

async function apiSystem() {
  const all = ((await listApps()) || {}).apps || [];
  const ids = new Set(all.map((a) => a.id));
  const settings = SETTINGS_APPS.filter(([id]) => ids.has(id)).map(([id, label]) => ({ id, label: tr(label) }));
  return { settings };
}

// Recent apps: the apps you opened that are still running (only apps on the home screen,
// not Home+ itself), most recently used first. One that stopped is forgotten, so webOS
// starting it again in the background doesn't bring it back.
async function apiRunning() {
  const [r, apps] = await Promise.all([luna(APPMGR + '/running', {}), apiApps()]);
  const byId = new Map(apps.map((a) => [a.id, a]));
  const running = new Set(((r && r.running) || []).map((x) => x.id));
  if (r && r.returnValue !== false) {
    for (const id of [...lastUsed.keys()]) if (!running.has(id)) lastUsed.delete(id);
    saveRecents();
  }
  const opened = [...running].filter((id) => byId.has(id) && lastUsed.has(id));
  opened.sort((a, b) => lastUsed.get(b) - lastUsed.get(a));
  return { apps: opened.map((id) => byId.get(id)) };
}

const showToast = (message) => luna('luna://com.webos.notification/createToast', { sourceId: NATIVE_ID, message: String(message).slice(0, 200) });
let hint = null; /* the toast waiting for its app to open: { message, timer } */

// Opens an app. toast: a hint shown by the system, so it appears over the app that just opened.
async function openApp(id, params, toast, recommendationId) {
  clearWake();
  const video = youtube.contentId(id, recommendationId); /* one from the owner's YouTube subscriptions */
  // Stock YouTube declares deeplinkingParams ($CONTENTID); YouTube AdFree (webosbrew/youtube-webos)
  // omits it and reads params.contentTarget directly on launch.
  const direct = video
    ? (await recommendations.open(id, video)) || await luna(APPMGR + '/launch', { id, params: { contentTarget: video } })
    : recommendationId ? await recommendations.launch(id, recommendationId) : null;
  const openedTitle = direct && direct.returnValue !== false;
  const r = openedTitle ? direct : await luna(APPMGR + '/launch', params ? { id, params } : { id });
  if (toast && !openedTitle && r && r.returnValue !== false) {
    if (hint) clearTimeout(hint.timer);
    const h = hint = { message: toast, timer: setTimeout(() => { hint = null; showToast(h.message); }, 1500) };
  }
  return r;
}

// What happened since: the hint says this instead, or, gone already, this follows it.
function tellInstead(message) {
  if (hint) hint.message = message;
  else showToast(message);
}

// OK on a title in the Top Shelf: its app has opened, and now its server has it play the title. The launcher has
// its answer by then: this takes seconds, and is all that polls, only after an OK. A new run replaces the last, and
// once the app has been in front any other app there ends it for good (onForeground; right after the launch Home+
// still is, which doesn't count), so nothing starts behind your back. If it can't be done, the toast OK has always shown.
async function playInBackground(m, app, item, fromStart, run) {
  const stillWanted = () => run === resumeRun;
  if (await m.playOnTV({ id: item.id, fromStart }, stillWanted) || !stillWanted()) return;
  tellInstead(await whereItIs(app, item));
}

// Where a title Home+ couldn't have its app play is: the hint over the app instead
async function whereItIs(app, item) {
  if (!titles[app]) await listApps();
  return tr('“%s” is in %s’s Continue Watching', item.name, titles[app] || app);
}

// The deadline runs on the service's monotonic clock. Setting the TV's date, losing
// the launcher or a late Keep from a previous check must never make a trial permanent.
const trialClock = () => process.uptime() * 1000;
function renewTrial() {
  const trial = homeTrial;
  const ms = Number(process.env.HOMEPLUS_HOME_TRIAL_MS) || 60000; /* tests: a shorter countdown */
  clearTimeout(trial.timer);
  trial.until = trialClock() + ms;
  trial.timer = setTimeout(() => {
    if (homeTrial === trial) restoreTrial().catch((e) => log('Home trial:', e.message));
  }, ms);
}

async function restoreTrial() {
  clearTrial();
  try { await applyHomeMode(); }
  catch (e) {
    // Even a temporary refusal to release a redirect mustn't strand the Home button.
    setTimeout(() => {
      if (!uninstalling && !homeTrial && homeMode(readConfig()) === 'off')
        restoreTrial().catch((err) => log('Home trial:', err.message));
    }, 2000).unref();
    throw e;
  }
}

async function checkHome(b, cfg) {
  if (homeChooser.installed()) {
    if (homeTrial) await restoreTrial();
    throw new Error(tn('Home Chooser sets what the Home button opens'));
  }
  if (b.trial === 'start') {
    if (homeTrial || cfg.defaultHomeEnabled || homeMode(cfg) !== 'off' || !['watch', 'redirect'].includes(b.mode) ||
        redirectTarget || keyFilter.takes('home') || hookHome() || await leftRedirect(true) || homeChooser.installed() || uninstalling)
      throw new Error(tn('This Home button check is no longer available.'));
    homeTrial = { id: crypto.randomBytes(16).toString('hex'), mode: b.mode, welcome: b.onboarded === false };
    try { await applyHomeMode(); }
    catch (e) { await restoreTrial(); throw e; }
    if (homeTrial) renewTrial();
    return;
  }
  if (!homeTrial || b.trialId !== homeTrial.id || !['extend', 'restore', 'keep'].includes(b.trial))
    throw new Error(tn('This Home button check is no longer available.'));
  if (b.trial === 'restore') return restoreTrial();
  if (trialClock() >= homeTrial.until) {
    await restoreTrial();
    throw new Error(tn('This Home button check is no longer available.'));
  }
  if (b.trial === 'extend') return renewTrial();

  // Keep writes only the confirmed fields. Settings saved during the trial survive.
  cfg.homeMode = homeTrial.mode;
  cfg.homeOverride = cfg.homeAsked = true;
  if (homeTrial.welcome) cfg.onboarded = false;
  writeConfig(cfg);
  clearTrial();
}

// Refuse concurrent changes instead of queuing them behind a pending Default Home check.
async function setHome(b) {
  if (changingHome || uninstalling) throw new Error(tn('A Home change is already in progress'));
  changingHome = true;
  try {
    const cfg = readConfig();
    if (b.trial !== undefined) return await checkHome(b, cfg);
    if (homeTrial) throw new Error(tn('A Home change is already in progress'));
    return await changeHome(b, cfg);
  } finally { changingHome = false; }
}

// What Settings' Remote page changes: the Home button's mode, and the Settings and Input buttons.
// With Home Chooser, the Home button is asked of it (chooser: true).
async function changeHome(b, cfg) {
  if (b.defaultHome === true && homeMode(cfg) === 'chooser') throw new Error(tn('Home Chooser sets what the Home button opens'));
  /* cfg is read again after anything awaited: written as it was before, it would undo what was saved meanwhile */
  if (b.chooser === true) { await homeChooser.request(NATIVE_ID); cfg = readConfig(); } /* (it asks the owner "Use Home+ as Home?") */
  if (typeof b.defaultHome === 'boolean') {
    await systemHome.setEnabled(b.defaultHome); cfg = readConfig();
    if (!b.defaultHome) { dropHomeBind(); cfg.homeOverride = false; writeConfig(cfg); await applyHomeMode(); cfg = readConfig(); }
  }
  if (typeof b.startupEnabled === 'boolean') { cfg.startupEnabled = b.startupEnabled; writeConfig(cfg); }
  if (b.mode !== undefined) { await systemHome.setEnabled(false); cfg = readConfig(); }
  if (typeof b.settingsKey === 'boolean' || typeof b.inputKey === 'boolean') {
    const was = { settingsKey: cfg.settingsKey, inputKey: cfg.inputKey };
    if (typeof b.settingsKey === 'boolean') setKeyBind(SETTINGS_KEY, b.settingsKey, cfg); /* the Settings key's bind */
    if (typeof b.inputKey === 'boolean') setKeyBind(INPUT_KEY, b.inputKey, cfg); /* the Input key's */
    const took = await applyKeyFilter();
    cfg = readConfig();
    if (took !== true && !fs.existsSync(path.dirname(INPUTHOOK_BINDS))) { /* the key filter is all that catches them: as they were */
      Object.assign(cfg, was);
      writeConfig(cfg);
      await applyKeyFilter();
      throw problem('the TV didn\'t take Home+\'s key filter: %s', took); /* (Settings says so) */
    }
  }
  if (typeof b.onboarded === 'boolean') { /* the welcome steps: false while they're on, true once done or skipped */
    cfg.onboarded = b.onboarded;
    if (b.mode === undefined && !b.asked) writeConfig(cfg);
  }
  if (b.mode !== undefined || b.asked) {
    if (b.mode === 'off') dropHomeBind();
    if (['redirect', 'watch'].includes(b.mode)) { cfg.homeMode = b.mode; cfg.homeOverride = true; }
    if (b.mode === 'off') cfg.homeOverride = false;
    if (b.asked) cfg.homeAsked = true;
    writeConfig(cfg);
    await unmountRedirect();
    await applyHomeMode();
  }
}

async function homeState() {
  // Probe capabilities first: a slow TV may outlast the countdown.
  const available = !readConfig().defaultHomeEnabled && await noFlashAvailable();
  const piccap = !!picCapture && await picCapture.available();
  const system = await systemHome.status();
  const cfg = readConfig(), mode = homeMode(cfg), active = !!redirectTarget || keyFilter.takes('home');
  const trial = mode !== 'chooser' && homeTrial && homeTrial.until ? homeTrial : null;
  const trialAvailable = mode === 'off' && !homeTrial && !cfg.defaultHomeEnabled && !active &&
    !hookHome() && !(await leftRedirect(true));
  return Object.assign({ mode: mode === 'off' && active ? 'redirect' : mode,
    trialId: trial ? trial.id : '', trialSeconds: trial ? Math.max(0, Math.ceil((trial.until - trialClock()) / 1000)) : 0,
    trialAvailable,
    noFlashActive: active, noFlashAvailable: available && mode !== 'chooser', settingsKey: settingsKeyState(),
    inputKey: keyState(INPUT_KEY), piccap }, system);
}

// Follow LG's system Audio Guidance setting (TV Settings -> General -> Accessibility -> Audio Guidance).
// When the TV reports option.audioGuidance ('on'/'off'), Home+'s spoken guidance mirrors it
// automatically — so users with Audio Guidance already enabled get speech immediately — and
// toggling Spoken guidance in Home+ flips the TV's own Audio Guidance setting directly.
let tvAudioGuidance = null; /* true ('on'), false ('off'), or null (not reported by the TV) */
let audioGuidanceRefused = false;
function watchAudioGuidance() {
  if (uninstalling) return;
  try {
    const sub = service.subscribe('luna://com.webos.settingsservice/getSystemSettings', {
      category: 'option', keys: ['audioGuidance'], subscribe: true
    });
    sub.on('response', (m) => {
      if (uninstalling) return;
      const p = m.payload || {};
      const val = p.settings && p.settings.audioGuidance;
      if (val !== 'on' && val !== 'off') {
        if (p.returnValue === false && !audioGuidanceRefused)
          log('audio guidance setting unavailable:', p.errorText || 'no reason given');
        audioGuidanceRefused = audioGuidanceRefused || p.returnValue === false;
        return;
      }
      const on = val === 'on';
      if (tvAudioGuidance === on) return;
      tvAudioGuidance = on;
      log('TV Audio Guidance is', val);
      emit('prefs');
    });
    sub.on('cancel', () => {
      if (uninstalling) return;
      log('TV Audio Guidance: subscription cancelled; retrying');
      const retry = setTimeout(watchAudioGuidance, 3000);
      if (retry.unref) retry.unref();
    });
  } catch (e) {
    log('audio guidance watch failed:', e.message);
    const retry = setTimeout(watchAudioGuidance, 10000);
    if (retry.unref) retry.unref();
  }
}
watchAudioGuidance();

function spokenEnabled(cfg) {
  return tvAudioGuidance !== null ? tvAudioGuidance : !!((cfg || readConfig()).prefs || {}).spoken;
}

function effectivePrefs(cfg) {
  const prefs = Object.assign({}, ((cfg || readConfig()).prefs) || {});
  if (tvAudioGuidance !== null) prefs.spoken = tvAudioGuidance;
  return prefs;
}

const isAudioGuidanceOff = (reply) => !!reply && (String(reply.errorCode) === '8101' || /audio guidance is off/i.test(String(reply.errorText || '')));

async function setTvAudioGuidance(on) {
  const r = await luna('luna://com.webos.settingsservice/setSystemSettings', {
    category: 'option', settings: { audioGuidance: on ? 'on' : 'off' }
  }, Math.min(3000, LUNA_TIMEOUT_MS));
  return !!(r && r.returnValue);
}

// webOS.js voiceReadout uses clear:true so moving focus replaces earlier speech. A
// refusal (including a timeout) leaves the preference off. Do not log the focused text.
async function speakOnce(text) {
  return luna('luna://com.webos.service.tts/speak', { text, clear: true }, Math.min(2000, LUNA_TIMEOUT_MS));
}

async function speak(text) {
  const reply = await speakOnce(text);
  if (!reply || !reply.returnValue) throw problem('Spoken guidance is unavailable.');
  return { returnValue: true };
}

let speechChange = 0;
async function savePrefs(b) {
  if (typeof b.spoken === 'boolean') {
    const change = ++speechChange;
    if (b.spoken && !spokenEnabled()) {
      let flippedTv = false;
      let reply = null;
      if (tvAudioGuidance === false) {
        if (!(await setTvAudioGuidance(true))) throw problem('Spoken guidance is unavailable.');
        flippedTv = true;
      } else {
        reply = await speakOnce(tr('Spoken guidance is on.'));
        if (isAudioGuidanceOff(reply)) {
          if (!(await setTvAudioGuidance(true))) throw problem('Spoken guidance is unavailable.');
          flippedTv = true;
          reply = null;
        }
      }
      if (flippedTv) {
        // /usr/sbin/tts reloads its Audio Guidance observer asynchronously after setSystemSettings.
        for (let tries = 0; tries < 12 && change === speechChange; tries++) {
          reply = await speakOnce(tr('Spoken guidance is on.'));
          if (reply && reply.returnValue) break;
          if (!isAudioGuidanceOff(reply)) break;
          await new Promise((done) => setTimeout(done, 150));
        }
      }
      if (!reply || !reply.returnValue) {
        if (flippedTv) {
          await setTvAudioGuidance(false);
          tvAudioGuidance = false;
        }
        throw problem('Spoken guidance is unavailable.');
      }
      if (change !== speechChange) {
        if (flippedTv) {
          await setTvAudioGuidance(false);
          tvAudioGuidance = false;
        }
        return effectivePrefs(); /* turned off while the sample was starting */
      }
      if (flippedTv) tvAudioGuidance = true;
    } else if (!b.spoken && tvAudioGuidance === true) {
      if (!(await setTvAudioGuidance(false))) throw problem('Spoken guidance is unavailable.');
      tvAudioGuidance = false;
      luna('luna://com.webos.service.tts/stop', {}, 1000).catch(() => {});
    }
  }
  setPrefs(b);
  return effectivePrefs();
}

function setPrefs(b) {
  const cfg = readConfig(), artless = (cfg.prefs || {}).appsWithoutArtwork, row = (cfg.prefs || {}).inputsRow === true;
  cfg.prefs = Object.assign({}, cfg.prefs, b);
  writeConfig(cfg);
  if ((cfg.prefs.inputsRow === true) !== row) emit('apps'); /* the inputs' row on or off: /api/apps lists the inputs or not */
  if (cfg.prefs.appsWithoutArtwork !== artless) emit('featured'); /* those apps' Top Shelf: the wallpaper, or what's trending */
  if (typeof b.ccBlurVideo === 'boolean') overlay.setFrameBlur(b.ccBlurVideo); /* (the panel open now too) */
  if (b.reduceTransparency === false || b.highContrast === false) overlay.syncFrames(cfg.prefs);
  return cfg.prefs;
}

const overlay = require('./overlay')({
  appDir: APP_DIR,
  nativeId: NATIVE_ID,
  port: IMAGE_PORT,
  token: TOKEN,
  appMgr: APPMGR,
  settingsApps: SETTINGS_APPS,
  homeTargets: ['recents', 'accessibility', 'settings', 'general', 'accounts', 'about', 'updates', 'display',
    'homeButton', 'remoteGuide', 'remoteAdvanced', 'presets', 'textDisplay', 'focusSettings', 'motionSettings', 'remoteControls', 'audioHints'],
  wantsFrames: (prefs) => !prefs.reduceTransparency && !prefs.highContrast,
  stateForPrefs: (prefs) => ({
    clock24: !!prefs.clock24, reduceMotion: !!prefs.reduceMotion, reduceTransparency: !!prefs.reduceTransparency,
    sounds: prefs.sounds !== false, shelfTurns: prefs.shelfTurns !== false, largeText: prefs.largeText || 0,
    highContrast: !!prefs.highContrast, strongFocus: !!prefs.strongFocus, showNames: !!prefs.showNames,
    columns: prefs.columns || 6, holdMs: prefs.holdMs || 0, slowRepeat: !!prefs.slowRepeat,
    pointerSpeed: prefs.pointerSpeed || 0, pointerOff: !!prefs.pointerOff, hideHints: !!prefs.hideHints,
    spoken: spokenEnabled({ prefs }), accessibilityPreset: prefs.accessibilityPreset || 'standard'
  }),
  luna,
  log,
  readConfig,
  lang,
  png,
  remove,
  control,
  homeChooser,
  picCapture,
  settingsKeyState,
  keyState,
  inputKey: INPUT_KEY,
  apiRunning,
  imageFile,
  emit,
  clearWake,
  isUninstalling: () => uninstalling,
  getLastForeground: () => lastForeground,
  quickSettings,
  inputPicker
});
overlay.startPreload();

const updates = require('./updates').createUpdates({
  version: pkg.version, readConfig, writeConfig
});
updates.start();

const settings = require('./settings')({
  log, readConfig: () => Object.assign({}, readConfig(), { prefs: effectivePrefs() }), setPrefs, home: homeState,
  setHome: (b) => (b && b.chooser === true && overlay.isOpen() ? overlay.deferHomeChooser() : setHome(b)),
  apps: apiApps, tvApps: async () => (await apiSystem()).settings,
  accounts: () => ({ stremio: stremioStatus(), trakt: trakt.status(), jellyfin: media.jellyfin.status(), plex: media.plex.status(), emby: media.emby.status(),
    tmdb: tmdb.status(), youtube: youtube.status(), stremioOrigin: stremioOrigin.status() }),
  version: pkg.version, elevated: isRoot, updates, language: languageState, wallpaper: () => wallpaper.status().set
});

async function handleApi(req, res) {
  const url = new URL(req.url, 'http://127.0.0.1');
  try {
    if (url.pathname === '/api/updates') {
      if (!['GET', 'POST'].includes(req.method)) return sendJSON(res, 405, { returnValue: false, errorText: 'Method not allowed' });
      return sendJSON(res, 200, req.method === 'POST' ? await updates.act(await readBody(req)) : updates.state());
    }
    if (url.pathname === '/api/apps') return sendJSON(res, 200, { apps: await apiApps(), wallpaper: wallpaper.status().path });
    if (url.pathname === '/api/stremio' || url.pathname === '/api/continue') {
      const source = url.searchParams.get('source');
      return sendJSON(res, 200, media[source] ? await apiMediaContinue(source) : await apiContinue());
    }
    if (url.pathname === '/api/featured') return sendJSON(res, 200, await apiFeatured(String(url.searchParams.get('app') || '')));
    if (url.pathname === '/api/overlay' && req.method === 'POST') { /* the Control Center over other apps */
      return sendJSON(res, 200, (await overlay.event(await readBody(req))) || { returnValue: true });
    }
    if (url.pathname === '/api/control') { /* the Control Center: GET its state, POST {action, value} */
      if (req.method === 'POST') {
        const b = await readBody(req);
        if (b.action === 'input') clearWake();
        await control.act(String(b.action || ''), b.value, b);
        log('control:', b.action, b.value === undefined ? '' : b.value);
      }
      return sendJSON(res, 200, await control.state());
    }
    const mm = /^\/api\/(stremio|jellyfin|plex|emby)\/(status|link|disconnect|server)$/.exec(url.pathname);
    if (mm) { /* sign-in: a code (and a QR code, through us, for Stremio and Plex) approved elsewhere; Emby's is the keys page's */
      const m = mm[1] === 'stremio' ? { status: stremioStatus, startLink: stremioStartLink, disconnect: stremioSignOut } : media[mm[1]];
      const withQr = (st) => (st.pending && st.pending.qr ? Object.assign({}, st, { pending: Object.assign({}, st.pending, { qr: proxied(st.pending.qr) }) }) : st);
      if (mm[2] === 'status') return sendJSON(res, 200, withQr(m.status()));
      if (req.method !== 'POST') return sendJSON(res, 405, { returnValue: false, errorText: 'POST only' });
      if (mm[2] === 'link' && m.startLink) return sendJSON(res, 200, withQr(await m.startLink()));
      if (mm[2] === 'disconnect') return sendJSON(res, 200, await m.disconnect());
      if (mm[2] === 'server' && m.setServer) return sendJSON(res, 200, m.setServer((await readBody(req)).url));
    }
    if (url.pathname === '/api/system') return sendJSON(res, 200, await apiSystem());
    if (url.pathname === '/api/running') return sendJSON(res, 200, await apiRunning());
    if (url.pathname === '/api/close' && req.method === 'POST') {
      const b = await readBody(req);
      const ids = b.all ? (await apiRunning()).apps.map((a) => a.id) : [String(b.id || '')].filter(Boolean);
      for (const id of ids) {
        await luna(APPMGR + '/closeByAppId', { id });
        lastUsed.delete(id); /* out of Recents until you open it again */
      }
      saveRecents();
      log('closed', ids);
      return sendJSON(res, 200, { returnValue: true, closed: ids });
    }
    if (url.pathname === '/api/remove' && req.method === 'POST') return sendJSON(res, 200, await deleteApp(String((await readBody(req)).id || '')));
    if (url.pathname === '/api/uninstall' && req.method === 'POST') {
      return sendJSON(res, 200, Object.assign({ returnValue: true }, await uninstall()));
    }
    if (url.pathname === '/api/home') { /* (the config is read once the body is in: a sign-in may save it meanwhile) */
      const b = req.method === 'POST' ? await readBody(req) : null;
      if (b) await setHome(b);
      return sendJSON(res, 200, await homeState());
    }
    if (url.pathname === '/api/settings' && req.method === 'POST') { /* Settings over other apps: its pages, {row, dir} changes one first */
      const b = await readBody(req);
      if (b.row) await settings.act(String(b.row), b.dir === -1 || b.dir === 'next' ? b.dir : 1);
      return sendJSON(res, 200, Object.assign(await settings.state(), { frame: overlay.frameFile() }));
    }
    if (url.pathname === '/api/events') return listen(req, res);
    if (url.pathname === '/api/key' && req.method === 'POST') return sendJSON(res, 200, await remoteKey(String((await readBody(req)).key || '')));
    if (url.pathname === '/api/wallpaper') { /* the picture behind apps with no artwork: whether there's one, and removing it */
      if (req.method === 'POST' && (await readBody(req)).remove === true) wallpaper.remove();
      return sendJSON(res, 200, wallpaper.status());
    }
    if (url.pathname === '/api/keys') return sendJSON(res, 200, keysPage.status());
    if (url.pathname === '/api/keys/open' && req.method === 'POST') {
      const wanted = (await readBody(req)).for; /* "emby": its sign-in, not the keys; "wallpaper": a picture */
      try { return sendJSON(res, 200, await keysPage.open(wanted)); } catch (e) { return sendJSON(res, 200, { open: false, errorText: lang.shown(e) }); }
    }
    if (url.pathname === '/api/keys/close' && req.method === 'POST') { keysPage.close(); return sendJSON(res, 200, keysPage.status()); }
    if (url.pathname === '/api/keys/qr') {
      const png = keysPage.qrPng();
      if (!png) return sendJSON(res, 404, { returnValue: false, errorText: 'the keys page isn\'t open' });
      res.writeHead(200, { 'Content-Type': 'image/png', 'Content-Length': png.length, 'Cache-Control': 'no-store' });
      return res.end(png);
    }
    const code = /^\/api\/about\/qr\/([^/]+)$/.exec(url.pathname);
    if (code) { /* QR codes for a phone: Home+'s GitHub page, compatibility report, translation correction (about.js) */
      const png = about.qrPng(code[1]);
      if (!png) return sendJSON(res, 404, { returnValue: false, errorText: 'not found' });
      res.writeHead(200, { 'Content-Type': 'image/png', 'Content-Length': png.length, 'Cache-Control': 'no-store' });
      return res.end(png);
    }
    if (url.pathname === '/api/trakt/status') return sendJSON(res, 200, trakt.status());
    if (url.pathname === '/api/trakt/link' && req.method === 'POST') return sendJSON(res, 200, await trakt.startDevice());
    if (url.pathname === '/api/trakt/disconnect' && req.method === 'POST') return sendJSON(res, 200, trakt.disconnect());
    if (url.pathname === '/api/youtube/status') return sendJSON(res, 200, youtube.status());
    if (url.pathname === '/api/youtube/link' && req.method === 'POST') return sendJSON(res, 200, await youtube.startDevice());
    if (url.pathname === '/api/youtube/disconnect' && req.method === 'POST') return sendJSON(res, 200, youtube.disconnect());
    if (url.pathname === '/api/launch' && req.method === 'POST') {
      const { id, params, toast, recommendationId } = await readBody(req);
      if (!id) return sendJSON(res, 400, { returnValue: false, errorText: 'id is required' });
      const input = inputLaunch(id); /* (an input behind an AV receiver: its port, told which device) */
      return sendJSON(res, 200, await openApp(input.id, input.params || params, toast, recommendationId));
    }
    if (url.pathname === '/api/resume' && req.method === 'POST') { /* OK on a Jellyfin or Stremio card: { app, source, id, fromStart } */
      const { app, source, id, fromStart } = await readBody(req);
      const origin = source === 'stremio', m = origin ? (app === stremioOrigin.APP ? stremioPlays : null) : media[source];
      const run = resumeRun = { app, seen: false };
      if (!app || !m || !m.playOnTV) return sendJSON(res, 400, { returnValue: false, errorText: 'app and a source that can play are required' });
      const item = await m.known(id);
      if (!item) return sendJSON(res, 404, { returnValue: false, errorText: 'that title isn\'t in the list' });
      const hint = tr((item.positionTicks || item.position) && !fromStart ? 'Resuming “%s”' : 'Playing “%s”', item.name);
      if (origin && !fromStart && await stremioOrigin.takesLinks()) { /* Stremio Origin opens it by its link, as its own Continue Watching card does */
        const target = stremioOrigin.link(item), front = lastForeground;
        if (!target) return sendJSON(res, 404, { returnValue: false, errorText: 'Stremio Origin can\'t be sent to that title' });
        /* (closed first if it runs; not launched if another OK, or another app, came meanwhile) */
        if (!(await stremioOrigin.closed(() => run === resumeRun && lastForeground === front))) return sendJSON(res, 200, { returnValue: true, superseded: true });
        return sendJSON(res, 200, await openApp(app, { contentTarget: target }, hint));
      }
      if (origin && !fromStart && !stremioOrigin.status().paired) return sendJSON(res, 200, await openApp(app, null, await whereItIs(app, item))); /* (one before 1.2, unpaired: it only opens) */
      const r = await openApp(app, origin ? { cast: 1 } : null, hint); /* ("cast": no trailer before the title) */
      if (r && r.returnValue !== false) playInBackground(m, app, item, !!fromStart, run).catch((e) => log('resume failed', e.message));
      return sendJSON(res, 200, r);
    }
    const so = /^\/api\/stremio-origin\/(status|pair|code|cancel|forget)$/.exec(url.pathname);
    if (so) { /* pairing with Stremio Origin: it shows a code, typed in Home+ */
      if (so[1] === 'status') return sendJSON(res, 200, stremioOrigin.status());
      if (req.method !== 'POST') return sendJSON(res, 405, { returnValue: false, errorText: 'POST' });
      if (so[1] === 'pair') { /* it opens, and shows its code once it's up: the launcher, hidden by then, asks when it's back */
        const r = await openApp(stremioOrigin.APP, null, tr(PAIR_HINT));
        if (!r || r.returnValue === false) return sendJSON(res, 200, { error: 'unopened' });
        stremioOrigin.pair().then((p) => { if (PAIR_FAILED[p.error]) tellInstead(tr(PAIR_FAILED[p.error])); })
          .catch((e) => log('stremio origin: pairing failed', e.message));
        return sendJSON(res, 200, stremioOrigin.status());
      }
      if (so[1] === 'code') return sendJSON(res, 200, await stremioOrigin.code(String((await readBody(req)).code || '')));
      if (so[1] === 'cancel') stremioOrigin.cancel();
      else stremioOrigin.forget('in Settings');
      return sendJSON(res, 200, stremioOrigin.status());
    }
    if (url.pathname === '/api/layout') {
      const l = req.method === 'POST' ? await readBody(req) : null;
      const cfg = readConfig();
      if (l) {
        cfg.layout = { order: Array.isArray(l.order) ? l.order.map(String) : [], hidden: Array.isArray(l.hidden) ? l.hidden.map(String) : [] };
        writeConfig(cfg);
      }
      return sendJSON(res, 200, cfg.layout || { order: [], hidden: [] });
    }
    if (url.pathname === '/api/language') { /* (the config is read once the body is in, as /api/home's) */
      if (req.method === 'POST') setLanguage(await readBody(req));
      return sendJSON(res, 200, languageState());
    }
    if (url.pathname === '/api/speak' && req.method === 'POST') {
      const { text } = await readBody(req);
      if (!spokenEnabled() || typeof text !== 'string' || text.length > 512 || !text.trim())
        throw problem('Spoken guidance is unavailable.');
      return sendJSON(res, 200, await speak(text));
    }
    if (url.pathname === '/api/prefs') { // launcher preferences, e.g. {"sounds": false}
      const b = req.method === 'POST' ? await readBody(req) : null;
      return sendJSON(res, 200, b ? await savePrefs(b) : effectivePrefs());
    }
    if (url.pathname === '/api/log' && req.method === 'POST') {
      const b = await readBody(req);
      log('native:', String(b.message || '').slice(0, 500));
      return sendJSON(res, 200, { returnValue: true });
    }
    const img = /^\/img\/([0-9a-f]{16})$/.exec(url.pathname);
    if (img && remoteImages.has(img[1])) {
      const entry = remoteImages.get(img[1]);
      remoteImages.delete(img[1]);
      remoteImages.set(img[1], entry);
      return sendImage(img[1], entry, res);
    }
    sendJSON(res, 404, { returnValue: false, errorText: 'not found' });
  } catch (e) {
    log('api error', url.pathname, e.message);
    sendJSON(res, 500, { returnValue: false, errorText: lang.shown(e) }); /* (in the language in use: the launcher says it) */
  }
}

const imageServer = http.createServer(async (req, res) => {
  try {
    /* without the token: only whether Home+ is set up (the launcher asks before it has one) */
    if ((req.url || '') === '/api/status' && isLocalHost(req) && !req.headers.origin) {
      tokenWritten = writeToken(); /* again: installing the launcher replaces its folder */
      writeLanguage();
      const cfg = readConfig();
      return sendJSON(res, 200, {
        id: pkg.name, /* (the launcher checks it's its own: the old Home+'s, still installed, takes the same port) */
        version: pkg.version, elevated: isRoot(), token: tokenWritten,
        bootScript: fs.existsSync(INITD), homeAsked: !!cfg.homeAsked, homeMode: homeMode(cfg), onboarded: onboarded(cfg),
        tmdbConfigured: !!cfg.tmdbKey,
        language: lang.tag() /* (before the launcher asks for anything else: what it shows next is in it) */
      });
    }
    /* the launcher just had Homebrew Channel elevate us: exit so the next start runs as root.
     * Refused once elevated, so it can't be used to knock a working service over. */
    if ((req.url || '') === '/api/restart' && req.method === 'POST' && isLocalHost(req) && !req.headers.origin && !isRoot()) {
      log('restart requested (not elevated yet)');
      sendJSON(res, 200, { returnValue: true });
      setTimeout(() => process.exit(0), 200);
      return;
    }
    if (!allowed(req)) {
      res.writeHead(403);
      res.end();
      return;
    }
    if (/^\/(api|img)\//.test(req.url || '')) return handleApi(req, res);
    const wall = /^\/wallpaper\/([0-9a-f]{16})$/.exec(req.url || '');
    if (wall) { /* the wallpaper, by its version: a new picture is a new address, so this one never changes */
      const jpeg = wallpaper.read(wall[1]);
      res.writeHead(jpeg ? 200 : 404, jpeg ? { 'Content-Type': 'image/jpeg', 'Content-Length': jpeg.length, 'Cache-Control': 'no-store' } : {});
      return res.end(jpeg || undefined);
    }
    const m = /^\/(icon|art)\/([^/?]+)/.exec(req.url || '');
    let id = null;
    try { id = m ? decodeURIComponent(m[2]) : null; } catch (e) { /* malformed: not found */ }
    const file = id ? await imageFile(m[1], id) : null;
    if (!file) {
      res.writeHead(404);
      res.end();
      return;
    }
    res.writeHead(200, {
      'Content-Type': MIME[path.extname(file).toLowerCase()] || 'application/octet-stream',
      'Cache-Control': 'max-age=604800'
    });
    fs.createReadStream(file).on('error', () => res.end()).pipe(res);
  } catch (e) {
    log('http error:', e.message);
    if (!res.headersSent) sendJSON(res, 500, { returnValue: false, errorText: 'internal error' });
    else res.end();
  }
});
imageServer.headersTimeout = 10000; /* a request never sent whole doesn't keep its socket (Node 16 sets no limit; */
imageServer.requestTimeout = 30000; /* Node 8 has neither, but closes a socket idle for 2 minutes) */
imageServer.on('error', (e) => log('image server error', e.message));
imageServer.listen(IMAGE_PORT, '127.0.0.1', () => log('image server listening on', IMAGE_PORT));

// ---- Trakt over Luna (for setup from a terminal)
// The Control Center's actions, for remote buttons through LG Input Hook: {"action": "powerOff" |
// "screenOff" | "sound" | "sleepTimer" | "input", "value": ...} (see service/control.js).
register('control', async (msg) => {
  const p = msg.payload || {};
  try {
    await control.act(String(p.action || ''), p.value, p);
    msg.respond(Object.assign({ returnValue: true }, await control.state()));
  } catch (e) {
    fail(msg, e.message);
  }
});

// TMDB, for what's popular on streaming apps: {"key"} is a v3 API key or a Read Access Token
// ("" removes it); {"region"} the country whose catalogs to show ("" is the TV's store country).
register('tmdbSetup', async (msg) => {
  const p = msg.payload || {};
  try {
    let st = tmdb.status();
    if ('region' in p) st = tmdb.setRegion(p.region);
    if ('key' in p) st = await tmdb.setKey(p.key);
    msg.respond(Object.assign({ returnValue: true }, st));
  } catch (e) {
    fail(msg, e.message);
  }
});

register('traktSetup', (msg) => {
  const p = msg.payload || {};
  if (!p.clientId) return fail(msg, 'clientId is required');
  msg.respond(Object.assign({ returnValue: true }, trakt.setup(p.clientId, p.clientSecret || '')));
});
register('traktStatus', (msg) => msg.respond(Object.assign({ returnValue: true }, trakt.status())));
register('traktLink', async (msg) => {
  try { msg.respond(Object.assign({ returnValue: true }, await trakt.startDevice())); } catch (e) { fail(msg, e.message); }
});
register('traktDisconnect', (msg) => msg.respond(Object.assign({ returnValue: true }, trakt.disconnect())));

service.register('ping', (msg) => {
  msg.respond({ returnValue: true, version: pkg.version, uid: process.getuid ? process.getuid() : null, imagePort: IMAGE_PORT });
});

// ------------------------------------------------------------------ Stremio

let cache = { at: 0, items: null };
let continued = new Map(); /* the last Continue Watching list's titles by id, as they came (OK on a card plays one) */

const META = 'https://images.metahub.space';

function parseVideoId(videoId) {
  // series episodes look like "tt0903747:2:5"; anime ids like "kitsu:42189:1" are show:episode, no season
  const m = /^(.+):(\d+):(\d+)$/.exec(videoId || '');
  if (!m) return { season: 0, episode: 0 };
  if (/^(kitsu|mal|anilist|anidb)$/.test(m[1])) return { season: 0, episode: +m[3] };
  return { season: +m[2], episode: +m[3] };
}

// Stremio ids keep their colons in deep links (tt0903747:2:5).
const enc = (s) => encodeURIComponent(s).replace(/%3A/gi, ':');

function toItem(li) {
  const st = li.state || {};
  const id = li._id;
  const imdb = /^tt\d+$/.test(id);
  const videoId = st.video_id || (li.type === 'movie' ? id : '');
  const ep = parseVideoId(videoId);
  const duration = st.duration || 0;
  const offset = st.timeOffset || 0;
  // Full-screen hero gets the large artwork; the small cards only need medium.
  const largeMeta = (u) => String(u || '').replace(/^https:\/\/images\.metahub\.space\/(background|poster)\/(?:small|medium)\//, `${META}/$1/large/`);
  const background = largeMeta(li.background) || (imdb ? `${META}/background/large/${id}/img` : '');
  const thumbnail = imdb ? `${META}/background/medium/${id}/img` : (largeMeta(li.background) || largeMeta(li.poster) || '');
  return {
    id,
    type: li.type,
    name: li.name,
    poster: li.poster || '',
    background,
    thumbnail,
    logo: li.logo || (imdb ? `${META}/logo/medium/${id}/img` : ''),
    season: ep.season,
    episode: ep.episode,
    progress: duration ? Math.min(1, offset / duration) : 0,
    remainingMin: duration ? Math.max(1, Math.round((duration - offset) / 60000)) : 0,
    videoId: videoId || id, /* what Stremio Origin plays (OK on the card), from position (seconds) */
    position: Math.floor(offset / 1000),
    lastWatched: st.lastWatched || li._mtime || '',
    deepLink: `stremio:///detail/${enc(li.type)}/${enc(id)}` + (videoId ? '/' + enc(videoId) : '')
  };
}

async function continueWatching(authKey) {
  const lib = await stremio('datastoreGet', { authKey, collection: 'libraryItem', ids: [], all: true });
  return sortStable((lib || []).filter((li) => (!li.removed || li.temp) && li.state && li.state.timeOffset > 0),
    (a, b) => String(b.state.lastWatched || '').localeCompare(String(a.state.lastWatched || '')))
    .slice(0, 15)
    .map(toItem);
}

// ---- Stremio sign-in on the TV, like Stremio's own TV apps: a code and a QR
// code for link.stremio.com; you approve it on your phone, signed in to Stremio.
const STREMIO_LINK = process.env.HOMEPLUS_STREMIO_LINK || 'https://link.stremio.com';
const stremioLink = { pending: null, error: '', timer: null };

function stremioStatus() {
  const cfg = readConfig();
  const p = stremioLink.pending;
  if (p && Date.now() > p.expires_at) stremioLink.pending = null;
  return {
    connected: !!cfg.stremioAuthKey,
    user: cfg.stremioEmail || '',
    pending: stremioLink.pending ? { code: p.code, url: 'link.stremio.com', qr: p.qrcode } : null, // the code goes in there
    error: stremioLink.error
  };
}

async function stremioStartLink() {
  stremioLink.error = '';
  const r = await requestJSON('GET', `${STREMIO_LINK}/api/v2/create?type=Create`);
  const res = r.json && r.json.result;
  if (r.status !== 200 || !res || !res.code) {
    stremioLink.error = tr('Stremio didn\u2019t give a sign-in code. Try again.');
    return stremioStatus();
  }
  const p = stremioLink.pending = { code: res.code, link: res.link, qrcode: res.qrcode, expires_at: Date.now() + 10 * 60 * 1000 };
  log('stremio: link code issued');
  clearTimeout(stremioLink.timer);
  /* Asks about this code, p, while it's the one on show: after anything awaited, a sign-out or another code asked
   * for meanwhile ends it there, with nothing kept and nothing asked again. */
  const poll = async () => {
    if (stremioLink.pending !== p) return;
    if (Date.now() > p.expires_at) { stremioLink.pending = null; return; }
    try {
      const c = await requestJSON('GET', `${STREMIO_LINK}/api/v2/read?type=Read&code=${encodeURIComponent(p.code)}`);
      if (stremioLink.pending !== p) return;
      const key = c.json && c.json.result && c.json.result.authKey;
      if (key) {
        const cfg = readConfig();
        cfg.stremioAuthKey = key;
        writeConfig(cfg);
        cache = { at: 0, items: null };
        stremioLink.pending = null;
        log('stremio: signed in with a code');
        return;
      }
    } catch (e) {
      log('stremio: link poll error', e.message);
    }
    if (stremioLink.pending === p) stremioLink.timer = setTimeout(poll, 3000);
  };
  stremioLink.timer = setTimeout(poll, 3000);
  return stremioStatus();
}

// Signed out here at once, then Stremio is told: nothing is written once it has answered, so what's saved while it's
// asked (a setting, another sign-in) stays, and a code still on show isn't a sign-in any more.
async function stremioSignOut() {
  const cfg = readConfig(), key = cfg.stremioAuthKey;
  delete cfg.stremioAuthKey;
  delete cfg.stremioEmail;
  writeConfig(cfg);
  cache = { at: 0, items: null };
  clearTimeout(stremioLink.timer);
  stremioLink.timer = null;
  stremioLink.pending = null;
  if (key) {
    try { await stremio('logout', { type: 'Logout', authKey: key }); } catch (e) { /* best effort */ }
  }
  return stremioStatus();
}

register('stremioStatus', (msg) => {
  const cfg = readConfig();
  msg.respond({ returnValue: true, connected: !!cfg.stremioAuthKey, email: cfg.stremioEmail || '' });
});

register('stremioLogin', async (msg) => {
  const { email, password } = msg.payload || {};
  if (!email || !password) return fail(msg, 'email and password are required');
  try {
    const r = await stremio('login', { type: 'Login', email, password, facebook: false });
    if (!r || !r.authKey) throw new Error('No auth key returned');
    const cfg = readConfig();
    cfg.stremioAuthKey = r.authKey;
    cfg.stremioEmail = email;
    writeConfig(cfg);
    cache = { at: 0, items: null };
    msg.respond({ returnValue: true, connected: true });
  } catch (e) {
    fail(msg, e.message);
  }
});

register('stremioLogout', async (msg) => {
  try {
    await stremioSignOut();
    msg.respond({ returnValue: true, connected: false });
  } catch (e) {
    fail(msg, e.message);
  }
});

// A Jellyfin server Home+ can't find by itself (another network, a reverse proxy); "" forgets it.
register('jellyfinServer', (msg) => {
  try {
    msg.respond(Object.assign({ returnValue: true }, media.jellyfin.setServer(msg.payload.url)));
  } catch (e) {
    fail(msg, e.message);
  }
});


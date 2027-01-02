/* What Home+ sets up on the TV outside its own folders, and that it's harmless once Home+ is gone,
 * as the Homebrew Channel's rules ask: the boot script, linked (not copied) into the Homebrew
 * Channel's init.d, and LG Input Hook's binds for the Home and Settings keys, which do what the
 * keys do without Home+ once it's gone. Then Remove Home+, which takes it all away. The real
 * service, on a stand-in TV that Home+ 0.11 had set up. */
'use strict';

const test = require('node:test');
const assert = require('node:assert/strict');
const fs = require('fs');
const os = require('os');
const net = require('net');
const path = require('path');
const { spawn, spawnSync } = require('child_process');
const { startService, until, sleep, jsonLines } = require('./helpers');

const ROOT = path.join(__dirname, '..');
const OLD_SCRIPT = path.join(ROOT, 'service', 'settings-key.sh'); /* (0.11's) */
const KEY = path.join(ROOT, 'service', 'homeplus-key'); /* where the service is, on the TV */
const windows = process.platform === 'win32' && 'needs symlinks and sh'; /* a reason to skip */
let svc, dir, app, initd, bindsFile, lunaLog;
const binds = () => JSON.parse(fs.readFileSync(bindsFile, 'utf8'));
/* a Home bind's action, or null while the file is being written (the service writes it in place, as LG Input Hook reads it) */
const homeAction = (file = bindsFile) => { try { return JSON.parse(fs.readFileSync(file, 'utf8'))[773].action; } catch (e) { return null; } };
/* everyone else's binds, one of them made by hand to open Home+: only mentioning Home+ doesn't make a bind Home+'s */
const theirs = { 1: { action: 'launch', id: 'netflix' }, 2: { action: 'exec', command: 'echo hi' },
  500: { action: 'exec', command: 'luna-send -n 1 luna://com.webos.applicationManager/launch \'{"id":"com.github.pbalazaar.homeplus"}\'' } };
const others = (b) => ({ 1: b[1], 2: b[2], 500: b[500] });

test.before(async () => {
  dir = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-setup-'));
  fs.writeFileSync(path.join(dir, 'apps.txt'), 'netflix|Netflix');
  app = path.join(dir, 'applications', 'com.github.pbalazaar.homeplus'); /* Home+, installed */
  fs.mkdirSync(path.join(app, 'init.d'), { recursive: true });
  fs.copyFileSync(path.join(ROOT, 'native', 'appinfo.json'), path.join(app, 'appinfo.json'));
  fs.copyFileSync(path.join(ROOT, 'init.d', '50-homeplus'), path.join(app, 'init.d', '50-homeplus'));
  initd = path.join(dir, 'webosbrew', 'init.d'); /* with the copy of the boot script 0.11 made, and its log */
  fs.mkdirSync(initd, { recursive: true });
  fs.writeFileSync(path.join(initd, '50-homeplus'), '#!/bin/sh\n# Home+ 0.11\n', { mode: 0o755 });
  fs.writeFileSync(path.join(initd, '90-someone-else'), '#!/bin/sh\n', { mode: 0o755 });
  fs.writeFileSync(path.join(dir, 'webosbrew', 'homeplus-boot.log'), 'homeplus boot\n');
  fs.writeFileSync(path.join(dir, 'webosbrew', 'homeplus-boot.log.1'), 'homeplus boot (the one before)\n');
  /* the start-ups' history (the service's boot_history.c), with this start-up's boot script in it, the mark that leaves,
   * and the TV's /proc */
  fs.writeFileSync(path.join(dir, 'webosbrew', 'homeplus-boots.log'), '2026-11-28T14:04:30Z boot 3f2a9c1e up 51s: boot script started\n');
  fs.mkdirSync(path.join(dir, 'boot-script-ran'));
  fs.writeFileSync(path.join(dir, 'boot_id'), '3f2a9c1e-77d0-4c1b-9a51-0d6c2b8e4f10\n');
  fs.writeFileSync(path.join(dir, 'uptime'), '54.12 100.00\n');
  lunaLog = path.join(dir, 'luna.log');
  bindsFile = path.join(dir, 'lginputhook', 'keybinds.json');
  fs.mkdirSync(path.dirname(bindsFile));
  fs.writeFileSync(bindsFile, JSON.stringify(Object.assign({
    773: { action: 'launch', id: 'com.github.pmiraka.homeplus' }, /* made in LG Input Hook's app, as the README said, for Home+ under its old id */
    139: { action: 'exec', command: `sh ${OLD_SCRIPT}` } /* made by Home+ 0.11 */
  }, theirs)));
  svc = await startService(dir, {
    HOMEPLUS_APP_DIR: app, HOMEPLUS_INITD_DIR: initd, HOMEPLUS_INPUTHOOK_BINDS: bindsFile, HOMEPLUS_PREVIEW_LUNA_LOG: lunaLog,
    HOMEPLUS_BOOT_SCRIPT_MARK: path.join(dir, 'boot-script-ran'),
    HOMEPLUS_BOOT_ID_FILE: path.join(dir, 'boot_id'), HOMEPLUS_UPTIME_FILE: path.join(dir, 'uptime')
  });
});

test.after(async () => {
  if (svc) await svc.stop();
  fs.rmSync(dir, { recursive: true, force: true, maxRetries: 5 });
});

test('setup: the boot script is a link to the one in the package, in place of the old copy', { skip: windows }, async () => {
  const link = path.join(initd, '50-homeplus'), script = path.join(app, 'init.d', '50-homeplus');
  const linked = () => { try { return fs.readlinkSync(link) === script; } catch (e) { return false; } };
  await until(linked, 8000, 'the boot script to be linked');
  assert.ok(fs.statSync(link).mode & 0o100, 'run-parts runs only what it can execute');
  assert.equal((await svc.call('GET', '/api/status', { auth: false })).json.bootScript, true);
  assert.equal(fs.readFileSync(path.join(initd, '90-someone-else'), 'utf8'), '#!/bin/sh\n', 'other boot scripts stay');
});

test('setup: Home+\'s binds from before turn into ones that check for Home+, and everyone else\'s stay', async () => {
  const b = binds(), dirOf = path.dirname(bindsFile);
  /* plain commands (LG Input Hook runs a bind without a shell), each a script beside the binds */
  assert.deepEqual(b[773], { action: 'exec', command: `sh ${path.join(dirOf, 'homeplus-home.sh')}` });
  assert.deepEqual(b[139], { action: 'exec', command: `sh ${path.join(dirOf, 'homeplus-settings.sh')}` });
  assert.match(fs.readFileSync(path.join(dirOf, 'homeplus-home.sh'), 'utf8'), /com\.github\.pbalazaar\.homeplus.+\n.*com\.webos\.app\.home"/s);
  assert.match(fs.readFileSync(path.join(dirOf, 'homeplus-settings.sh'), 'utf8'), /homeplus-key settings .+\n.*com\.webos\.app\.quicksettings"/s);
  assert.deepEqual(others(b), theirs);
  assert.deepEqual((await svc.call('GET', '/api/home')).json.settingsKey, { available: true, on: true });
});

test('setup: the keys do what they do without Home+ once it\'s gone', { skip: windows }, () => {
  /* each bind run as LG Input Hook runs it, as a plain command (no shell), with a luna-send that notes its call */
  const bin = path.join(dir, 'bin'), calls = path.join(dir, 'calls');
  fs.mkdirSync(bin, { recursive: true });
  fs.writeFileSync(path.join(bin, 'luna-send'), '#!/bin/sh\necho "luna-send $*" >>"$CALLS"\n', { mode: 0o755 });
  const press = (command) => {
    fs.writeFileSync(calls, '');
    const [prog, ...args] = command.split(' ');
    const r = spawnSync(prog, args, { env: Object.assign({}, process.env, { PATH: `${bin}${path.delimiter}${process.env.PATH}`, CALLS: calls }) });
    assert.equal(r.status, 0, String(r.stderr));
    return fs.readFileSync(calls, 'utf8').trim();
  };
  const { 773: home, 139: settings } = binds();
  const appinfo = path.join(app, 'appinfo.json'), away = path.join(dir, 'appinfo.away');

  assert.equal(press(home.command), 'luna-send -n 1 luna://com.webos.applicationManager/launch {"id":"com.github.pbalazaar.homeplus"}');
  fs.renameSync(appinfo, away); /* Home+, removed */
  try {
    assert.equal(press(home.command), 'luna-send -n 1 luna://com.webos.applicationManager/launch {"id":"com.webos.app.home"}', 'LG\'s home screen');
  } finally {
    fs.renameSync(away, appinfo);
  }

  /* each key's script, pointing at a stand-in for the service's program that notes it ran, then at one that fails (the
   * service isn't answering), then at one that's gone. The Input script is written with the others; its bind is made in
   * Settings. */
  const stand = path.join(dir, 'homeplus-key'), fails = path.join(dir, 'homeplus-key-fails');
  fs.writeFileSync(stand, '#!/bin/sh\necho "homeplus-key $*" >>"$CALLS"\n', { mode: 0o755 });
  fs.writeFileSync(fails, '#!/bin/sh\necho nothing >&2\nexit 1\n', { mode: 0o755 });
  for (const [key, lg] of [
    ['home', 'com.webos.applicationManager/launch {"id":"com.github.pbalazaar.homeplus"}'], /* (Home+ is installed: opened all the same) */
    ['settings', 'com.webos.service.systemUIManager/launch {"appId":"com.webos.app.quicksettings"}'],
    ['input', 'com.webos.service.systemUIManager/launch {"appId":"com.webos.app.quickinputpicker"}']]) {
    const script = path.join(path.dirname(bindsFile), `homeplus-${key}.sh`), text = fs.readFileSync(script, 'utf8');
    try {
      fs.writeFileSync(script, text.split(KEY).join(stand));
      assert.equal(press(`sh ${script}`), `homeplus-key ${key}`);
      for (const other of [fails, path.join(dir, 'removed', 'homeplus-key')]) {
        fs.writeFileSync(script, text.split(KEY).join(other));
        assert.equal(press(`sh ${script}`), `luna-send -n 1 luna://${lg}`);
      }
    } finally {
      fs.writeFileSync(script, text);
    }
  }
  assert.equal(settings.command, `sh ${path.join(path.dirname(bindsFile), 'homeplus-settings.sh')}`);
});

test('setup: the program the keys run hands them to the service', { skip: windows }, async () => {
  const program = path.join(ROOT, 'service', 'build', process.platform, 'homeplus-key');
  const press = (key, env) => new Promise((resolve) => {
    const t0 = Date.now(), p = spawn(program, [key], { env: Object.assign({}, process.env,
      { HOMEPLUS_PORT: String(svc.port), HOMEPLUS_TOKEN_FILE: path.join(dir, 'api-token') }, env) });
    p.on('exit', (code, signal) => resolve({ took: code === 0, code, signal, ms: Date.now() - t0 }));
  });
  const launched = () => fs.readFileSync(lunaLog, 'utf8').split('\n').filter((l) => l.includes('/launch')).join('\n');
  assert.equal((await press('home')).code, 0);
  assert.match(launched(), /com\.webos\.applicationManager\/launch.*"id":"com\.github\.pbalazaar\.homeplus"/, 'Home opens Home+');
  assert.equal((await press('settings')).code, 0, 'Settings, the Control Center or LG\'s');
  assert.equal((await press('input')).code, 0);
  assert.equal((await press('volume')).code, 2, 'no other key');
  assert.equal((await press('settings', { HOMEPLUS_TOKEN_FILE: path.join(dir, 'none') })).code, 1, 'no token');
  fs.writeFileSync(path.join(dir, 'old-token'), 'f'.repeat(48));
  assert.equal((await press('settings', { HOMEPLUS_TOKEN_FILE: path.join(dir, 'old-token') })).code, 1, 'another\'s token: turned away');
  assert.equal((await press('settings', { HOMEPLUS_PORT: '1' })).code, 1, 'no service');
  const silent = net.createServer(() => {});
  await new Promise((resolve) => silent.listen(0, '127.0.0.1', resolve));
  const waited = await press('settings', { HOMEPLUS_PORT: String(silent.address().port) });
  silent.close();
  assert.ok(!waited.took && waited.ms >= 1000 && waited.ms < 4000, `one that doesn't answer is waited for two seconds: ${waited.ms} ms`);
});

test('setup: a Home bind made later in LG Input Hook\'s app gets the same check at once', async () => {
  const upgraded = binds()[773];
  fs.writeFileSync(bindsFile, JSON.stringify(Object.assign(binds(), { 773: { action: 'launch', id: 'com.github.pbalazaar.homeplus' } }), null, 2));
  await until(() => homeAction() === 'exec', 8000, 'the Home bind to be upgraded');
  assert.deepEqual(binds()[773], upgraded);
  assert.deepEqual(others(binds()), theirs);
});

test('setup: a bind of yours on the Settings key that only mentions Home+ stays yours', async () => {
  const before = binds();
  const yours = { action: 'exec', command: 'sh /home/root/com.github.pbalazaar.homeplus-notes.sh' };
  try { /* with the Home bind from LG Input Hook's app again: once it's upgraded, the service has looked at the file */
    fs.writeFileSync(bindsFile, JSON.stringify(Object.assign(binds(), { 139: yours, 773: { action: 'launch', id: 'com.github.pbalazaar.homeplus' } }), null, 2));
    await until(() => homeAction() === 'exec', 8000, 'the Home bind to be upgraded');
    assert.deepEqual(binds()[139], yours, 'not turned into Home+\'s');
    assert.equal((await svc.call('GET', '/api/home')).json.settingsKey.on, false, 'not Home+\'s');
    assert.equal((await svc.call('POST', '/api/home', { body: { settingsKey: false } })).status, 200);
    assert.deepEqual(binds()[139], yours, 'turning the Settings button off leaves it');
    assert.deepEqual(others(binds()), theirs);
  } finally {
    fs.writeFileSync(bindsFile, JSON.stringify(before, null, 2));
  }
});

test('setup: a keybinds.json that isn\'t JSON (LG Input Hook\'s app halfway through writing it, say) is left as it is', async () => {
  const good = fs.readFileSync(bindsFile, 'utf8'), bad = '{ "773": ';
  try {
    fs.writeFileSync(bindsFile, bad);
    const r = await svc.call('POST', '/api/home', { body: { settingsKey: true } });
    assert.equal(r.status, 500, 'Settings hears it didn\'t change');
    assert.match(r.json.errorText, /keybinds\.json isn't valid JSON/);
    await sleep(800); /* the service looks at a changed file 500 ms after: that writes nothing either */
    assert.equal(fs.readFileSync(bindsFile, 'utf8'), bad, 'byte for byte');
    assert.deepEqual((await svc.call('GET', '/api/home')).json.settingsKey, { available: true, on: false });
  } finally {
    fs.writeFileSync(bindsFile, good);
  }
});

test('setup: LG Input Hook installed after the service started still gets its Home bind upgraded', async () => {
  /* a second service, on a TV with no LG Input Hook yet */
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-setup-later-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const later = path.join(d, 'lginputhook', 'keybinds.json');
  const s = await startService(d, { HOMEPLUS_APP_DIR: app, HOMEPLUS_INITD_DIR: initd, HOMEPLUS_INPUTHOOK_BINDS: later, HOMEPLUS_BINDS_RETRY_MS: '200' });
  try {
    fs.mkdirSync(path.dirname(later)); /* LG Input Hook comes, and a Home bind is made in its app */
    fs.writeFileSync(later, JSON.stringify({ 773: { action: 'launch', id: 'com.github.pbalazaar.homeplus' } }));
    await until(() => homeAction(later) === 'exec', 8000, 'the Home bind to be upgraded');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('setup: the config and the binds are written whole, and the config stays root\'s alone', async () => {
  /* each is written beside itself, then takes its place: a power cut can't leave half of one */
  assert.equal((await svc.call('POST', '/api/prefs', { body: { sounds: false } })).status, 200);
  assert.equal((await svc.call('POST', '/api/home', { body: { inputKey: true } })).status, 200);
  assert.equal((await svc.call('POST', '/api/home', { body: { inputKey: false } })).status, 200);
  const halves = (d) => fs.readdirSync(d).filter((f) => f.endsWith('.tmp'));
  assert.deepEqual(halves(path.join(dir, 'config')), []);
  assert.deepEqual(halves(path.dirname(bindsFile)), []);
  assert.equal(JSON.parse(fs.readFileSync(path.join(dir, 'config', 'config.json'), 'utf8')).prefs.sounds, false);
  if (process.platform !== 'win32') { /* (the stand-in TV made it 0644: the service's own write makes it 0600) */
    assert.equal(fs.statSync(path.join(dir, 'config', 'config.json')).mode & 0o777, 0o600, 'sign-ins: root\'s alone');
  }
});

test('setup: the service\'s files in /tmp aren\'t written through links put there', { skip: windows }, async () => {
  /* a second service, its log and Recents (in /tmp on the TV, where anyone can make files) links to a file of root's */
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-setup-tmp-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const roots = path.join(d, 'config.json'), logFile = path.join(d, 'homeplus-service.log'), recents = path.join(d, 'homeplus-recents.json');
  fs.writeFileSync(roots, '{"signedIn": true}');
  fs.symlinkSync(roots, logFile);
  fs.symlinkSync(roots, recents);
  const s = await startService(d, { HOMEPLUS_LOG: logFile, HOMEPLUS_RECENTS_FILE: recents, HOMEPLUS_PREVIEW_FOREGROUND: 'netflix' });
  try {
    assert.equal((await s.call('POST', '/api/close', { body: { id: 'netflix' } })).status, 200); /* (it writes Recents) */
    assert.equal(fs.readFileSync(roots, 'utf8'), '{"signedIn": true}', 'what the links pointed to is untouched');
    for (const f of [logFile, recents]) {
      assert.ok(fs.lstatSync(f).isFile(), `${path.basename(f)}: a file of the service's own now`);
      assert.equal(fs.statSync(f).mode & 0o777, 0o600, `${path.basename(f)}: its own to read`);
    }
    assert.match(fs.readFileSync(logFile, 'utf8'), /closed \["netflix"\]/, 'and its log goes there');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('setup: FIFOs put at those names don\'t hold the service\'s start up', { skip: windows }, async () => {
  /* a second service, its log, Recents and PicCap's mark FIFOs (opening one waits for its other end) */
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-setup-fifo-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const logFile = path.join(d, 'homeplus-service.log'), recents = path.join(d, 'homeplus-recents.json'), mark = path.join(d, 'homeplus-piccap-paused');
  for (const f of [logFile, recents, mark]) assert.equal(spawnSync('mkfifo', [f]).status, 0, `mkfifo ${f}`);
  const s = await startService(d, { HOMEPLUS_LOG: logFile, HOMEPLUS_RECENTS_FILE: recents, HOMEPLUS_PICCAP_PAUSED: mark });
  try {
    assert.equal((await s.call('POST', '/api/close', { body: { id: 'netflix' } })).status, 200); /* (it writes Recents) */
    for (const f of [logFile, recents]) assert.ok(fs.lstatSync(f).isFile(), `${path.basename(f)}: a file of the service's own now`);
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

test('setup: the service adds its start to the start-ups\' history, beside the boot script\'s log', async () => {
  const history = path.join(dir, 'webosbrew', 'homeplus-boots.log');
  const { version } = JSON.parse(fs.readFileSync(path.join(ROOT, 'native', 'appinfo.json'), 'utf8'));
  const said = fs.readFileSync(history, 'utf8'); /* (another test's service, on the same init.d, adds its start too) */
  assert.match(said, /^2026-11-28T14:04:30Z boot 3f2a9c1e up 51s: boot script started\n/, 'added to');
  const v = version.replace(/[.*+?^${}()|[\]\\]/g, '\\$&'); /* (as itself in a regular expression) */
  assert.match(said, new RegExp(`\\n\\d{4}-\\d\\d-\\d\\dT\\d\\d:\\d\\d:\\d\\dZ boot 3f2a9c1e up 54s: service ${v} started\\n`));
  const ours = said.split('\n').filter((l) => l.includes(' boot 3f2a9c1e ')).join('\n'); /* (the other's on this machine's /proc) */
  assert.doesNotMatch(ours, /didn't run|no boot script/, 'the boot script ran in this start-up');
});

test('setup: the service\'s log of its start before is kept beside this one\'s', { skip: windows }, async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-setup-log-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const logFile = path.join(d, 'homeplus-service.log');
  fs.writeFileSync(logFile, 'the start before\n', { mode: 0o600 });
  const s = await startService(d, { HOMEPLUS_LOG: logFile });
  try {
    assert.equal(fs.readFileSync(logFile + '.1', 'utf8'), 'the start before\n');
    assert.equal(fs.statSync(logFile + '.1').mode & 0o777, 0o600, 'its own to read');
    assert.doesNotMatch(fs.readFileSync(logFile, 'utf8'), /the start before/, 'this start\'s log begins anew');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});

/* last: it removes Home+ */
test('setup: Remove Home+ takes away its boot script and log, its binds and its settings, and nothing else', async () => {
  const copy = () => { try { return fs.lstatSync(path.join(initd, '50-homeplus')).isFile(); } catch (e) { return false; } };
  await until(() => !copy(), 8000, 'the service to see to the boot script'); /* 2 s after it starts */
  fs.writeFileSync(path.join(dir, 'config', 'wallpaper.jpg'), 'a picture'); /* (the wallpaper is kept there: wallpaper.c) */
  for (const i of [0, 1]) fs.writeFileSync(path.join(dir, `show${i}.jpg`), 'a picture'); /* (the harness's titles') */
  const shelf = (await svc.call('GET', '/api/continue')).json.items.map((it) => it.background);
  assert.equal((await svc.call('GET', shelf[0])).status, 200);
  const kept = path.join(dir, 'config', 'images', shelf[0].slice('/img/'.length));
  await until(() => fs.existsSync(kept), 5000, 'a picture of what\'s watched to be kept');
  const r = await svc.call('POST', '/api/uninstall');
  assert.equal(r.status, 200);
  assert.equal(r.json.bootScript, true);
  assert.equal(r.json.inputhookBinds, 2);
  assert.throws(() => fs.lstatSync(path.join(initd, '50-homeplus')), /ENOENT/, 'the boot script');
  for (const f of ['homeplus-boot.log', 'homeplus-boot.log.1', 'homeplus-boots.log'])
    assert.equal(fs.existsSync(path.join(dir, 'webosbrew', f)), false, `its log: ${f}`);
  assert.ok(fs.existsSync(path.join(initd, '90-someone-else')), 'other boot scripts stay');
  assert.deepEqual(binds(), theirs);
  for (const f of ['homeplus-home.sh', 'homeplus-settings.sh', 'homeplus-input.sh'])
    assert.equal(fs.existsSync(path.join(path.dirname(bindsFile), f)), false, `the binds' ${f}`);
  assert.equal(fs.existsSync(path.join(dir, 'config')), false, 'settings, sign-ins, the wallpaper and other pictures');
  assert.equal((await svc.call('GET', shelf[1])).status, 200, 'the launcher is still there for a moment, and asks for one');
  await sleep(200);
  assert.equal(fs.existsSync(path.join(dir, 'config')), false, 'which isn\'t kept');
});

test('setup: Remove Home+ keeps its own elevation files until dev/remove runs, then cleans leftovers', async () => {
  const d = fs.mkdtempSync(path.join(os.tmpdir(), 'homeplus-uninstall-'));
  fs.writeFileSync(path.join(d, 'apps.txt'), 'netflix|Netflix');
  const appDir = path.join(d, 'applications', 'com.github.pbalazaar.homeplus');
  fs.mkdirSync(appDir, { recursive: true });
  const manifest = path.join(appDir, 'appinfo.json');
  fs.copyFileSync(path.join(ROOT, 'native', 'appinfo.json'), manifest);
  const panel = path.join(d, 'applications', 'com.github.pbalazaar.homeplus.panel', 'appinfo.json'); /* webOS 26's window */
  fs.mkdirSync(path.dirname(panel));
  fs.writeFileSync(panel, '{}');
  const elev = path.join(d, 'luna-service2-dev');
  const roles = path.join(elev, 'roles.d');
  fs.mkdirSync(roles, { recursive: true });
  const ownRole = path.join(roles, 'com.github.pbalazaar.homeplus.service.json');
  const oldRole = path.join(roles, 'com.github.pmiraka.homeplus.service.json');
  const otherRole = path.join(roles, 'org.webosbrew.hbchannel.service.json');
  for (const f of [ownRole, oldRole, otherRole]) fs.writeFileSync(f, '{}');
  const lunaLog = path.join(d, 'luna.log');
  const lines = () => jsonLines(lunaLog);
  const s = await startService(d, {
    HOMEPLUS_APP_DIR: appDir,
    HOMEPLUS_INITD_DIR: path.join(d, 'init.d'),
    HOMEPLUS_INPUTHOOK_BINDS: path.join(d, 'hook', 'keybinds.json'),
    HOMEPLUS_ELEVATION_DIR: elev,
    HOMEPLUS_PREVIEW_LUNA_LOG: lunaLog,
    HOMEPLUS_UNINSTALL_DELAY_MS: '50',
    HOMEPLUS_UNINSTALL_POLL_MS: '25',
    HOMEPLUS_UNINSTALL_WAIT_MS: '4000'
  });
  try {
    const r = await s.call('POST', '/api/uninstall');
    assert.equal(r.status, 200);
    assert.equal(fs.existsSync(oldRole), false, 'old package elevation files go immediately');
    assert.equal(fs.existsSync(ownRole), true, 'current elevation files stay until dev/remove runs');
    assert.equal(fs.existsSync(otherRole), true, 'other services stay untouched');
    const removed = () => lines().filter((l) => l.uri === 'luna://com.webos.appInstallService/dev/remove').map((l) => l.params.id);
    await until(() => removed().length, 4000, 'dev/remove called');
    await sleep(100);
    assert.deepEqual(removed(), ['com.github.pbalazaar.homeplus.panel'], 'its window goes first');
    fs.unlinkSync(panel);
    await until(() => removed().includes('com.github.pbalazaar.homeplus'), 4000, 'dev/remove called for Home+ itself');
    assert.equal(fs.existsSync(ownRole), true, 'elevation files still present while package is removing');
    fs.unlinkSync(manifest); /* simulate appInstallService removing the package */
    await until(() => !fs.existsSync(ownRole), 4000, 'leftover elevation files cleaned once package is gone');
    assert.equal(fs.existsSync(otherRole), true, 'other services still untouched');
  } finally {
    await s.stop();
    fs.rmSync(d, { recursive: true, force: true, maxRetries: 5 });
  }
});
